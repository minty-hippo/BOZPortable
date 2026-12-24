package com.bozportable.game;

import org.schabi.newpipe.extractor.InfoItem;
import org.schabi.newpipe.extractor.MediaFormat;
import org.schabi.newpipe.extractor.NewPipe;
import org.schabi.newpipe.extractor.ServiceList;
import org.schabi.newpipe.extractor.StreamingService;
import org.schabi.newpipe.extractor.downloader.Downloader;
import org.schabi.newpipe.extractor.downloader.Request;
import org.schabi.newpipe.extractor.downloader.Response;
import org.schabi.newpipe.extractor.search.SearchInfo;
import org.schabi.newpipe.extractor.services.youtube.linkHandler.YoutubeSearchQueryHandlerFactory;
import org.schabi.newpipe.extractor.stream.AudioStream;
import org.schabi.newpipe.extractor.stream.DeliveryMethod;
import org.schabi.newpipe.extractor.stream.StreamInfo;
import org.schabi.newpipe.extractor.stream.StreamInfoItem;
import org.schabi.newpipe.extractor.stream.VideoStream;

import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;

/**
 * The Kino theater's YouTube on Android (yt-dlp, which the other systems use, cannot run here): search, a video's
 * length and title, and its download, through NewPipeExtractor. Called from native code (src/android/and_youtube.cpp,
 * on the game's worker threads); results come back in the same text forms yt-dlp's output gave.
 */
public final class YouTube {
    private static final String TAG = "BOZportable";
    private static final String UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:128.0) Gecko/20100101 Firefox/128.0";
    private static volatile boolean sCancel;
    private static boolean sInit;

    private YouTube() {}

    /** The extractor's HTTP: plain HttpURLConnection. */
    private static final class Http extends Downloader {
        @Override
        public Response execute(Request request) throws java.io.IOException {
            HttpURLConnection c = (HttpURLConnection) new URL(request.url()).openConnection();
            c.setConnectTimeout(15000);
            c.setReadTimeout(30000);
            c.setRequestMethod(request.httpMethod());
            c.setRequestProperty("User-Agent", UA);
            for (Map.Entry<String, List<String>> h : request.headers().entrySet())
                for (String v : h.getValue())
                    c.addRequestProperty(h.getKey(), v);
            byte[] body = request.dataToSend();
            if (body != null) {
                c.setDoOutput(true);
                try (OutputStream os = c.getOutputStream()) {
                    os.write(body);
                }
            }
            int code = c.getResponseCode();
            InputStream in = code >= 400 ? c.getErrorStream() : c.getInputStream();
            String text = "";
            if (in != null) {
                try (InputStream is = in) {
                    java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                    byte[] b = new byte[16384];
                    int n;
                    while ((n = is.read(b)) > 0)
                        bo.write(b, 0, n);
                    text = new String(bo.toByteArray(), StandardCharsets.UTF_8);
                }
            }
            return new Response(code, c.getResponseMessage(), c.getHeaderFields(), text, c.getURL().toString());
        }
    }

    private static synchronized void init() {
        if (!sInit) {
            NewPipe.init(new Http());
            sInit = true;
        }
    }

    private static String clean(String s) {
        return s == null ? "" : s.replace("\r", " ").replace("\n", " ").replace("|||", "|");
    }

    /** "id|||seconds|||channel|||title" lines; null when the search failed. */
    public static String search(String query, int max) {
        try {
            init();
            StreamingService yt = ServiceList.YouTube;
            SearchInfo info = SearchInfo.getInfo(yt, yt.getSearchQHFactory().fromQuery(query,
                Collections.singletonList(YoutubeSearchQueryHandlerFactory.VIDEOS), ""));
            StringBuilder sb = new StringBuilder();
            int n = 0;
            for (InfoItem item : info.getRelatedItems()) {
                if (!(item instanceof StreamInfoItem))
                    continue;
                StreamInfoItem s = (StreamInfoItem) item;
                String id = yt.getStreamLHFactory().getId(s.getUrl());
                sb.append(id).append("|||").append(s.getDuration()).append("|||").append(clean(s.getUploaderName()))
                  .append("|||").append(clean(s.getName())).append('\n');
                if (++n >= max)
                    break;
            }
            return sb.toString();
        } catch (Throwable e) {
            Log.w(TAG, "YouTube search failed", e);
            return null;
        }
    }

    /** "seconds\ntitle"; null on failure. */
    public static String probe(String url) {
        try {
            init();
            StreamInfo si = StreamInfo.getInfo(ServiceList.YouTube, url);
            return si.getDuration() + "\n" + clean(si.getName());
        } catch (Throwable e) {
            Log.w(TAG, "YouTube probe failed", e);
            return null;
        }
    }

    public static void cancel() {
        sCancel = true;
    }

    /** a file from the web (a thumbnail): true when it arrived */
    public static boolean fetch(String url, String path) {
        try {
            return get(url, new File(path), false);
        } catch (Throwable e) {
            return false;
        }
    }

    // a stream in pieces (YouTube slows a single long request down to playback speed)
    private static boolean get(String url, File to, boolean chunked) throws java.io.IOException {
        final long piece = 4L << 20;
        long done = 0, total = -1;
        try (OutputStream out = new FileOutputStream(to)) {
            while (!sCancel) {
                HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(15000);
                c.setReadTimeout(30000);
                c.setRequestProperty("User-Agent", UA);
                if (chunked)
                    c.setRequestProperty("Range", "bytes=" + done + "-" + (done + piece - 1));
                int code = c.getResponseCode();
                if (code != 200 && code != 206) {
                    Log.w(TAG, "YouTube download: HTTP " + code);
                    c.disconnect();
                    return false;
                }
                if (chunked && total < 0) {
                    String cr = c.getHeaderField("Content-Range"); // bytes a-b/total
                    if (cr != null && cr.contains("/"))
                        try {
                            total = Long.parseLong(cr.substring(cr.lastIndexOf('/') + 1).trim());
                        } catch (NumberFormatException ignored) {}
                }
                long got = 0;
                try (InputStream in = c.getInputStream()) {
                    byte[] b = new byte[65536];
                    int n;
                    while (!sCancel && (n = in.read(b)) > 0) {
                        out.write(b, 0, n);
                        got += n;
                    }
                }
                done += got;
                if (!chunked || code == 200 || got == 0 || (total > 0 && done >= total))
                    break;
            }
        }
        return !sCancel && to.length() > 0;
    }

    private static boolean isMp4ish(MediaFormat f) {
        return f == MediaFormat.MPEG_4 || f == MediaFormat.M4A;
    }

    /**
     * Downloads a video for the theater. "FILE\n<path>" (one file with picture and sound), "SPLIT\n<video>\n<audio>"
     * (separate, for native code to join), or null on failure.
     */
    public static String download(String url, String outPath, String tmpDir) {
        sCancel = false;
        // a refused stream (HTTP 403: YouTube turns some of the extractor's links away) is asked for again once with
        // fresh links: the second answer often comes from another of YouTube's player clients
        for (int attempt = 0; attempt < 2 && !sCancel; ++attempt) {
            String r = downloadOnce(url, outPath, tmpDir);
            if (r != null)
                return r;
            Log.w(TAG, "YouTube download: attempt " + (attempt + 1) + " failed");
        }
        return null;
    }

    private static String downloadOnce(String url, String outPath, String tmpDir) {
        try {
            init();
            StreamInfo si = StreamInfo.getInfo(ServiceList.YouTube, url);
            // one file with both, mp4, at most 480 lines (the theater screen)
            VideoStream best = null;
            for (VideoStream v : si.getVideoStreams()) {
                if (v.getDeliveryMethod() != DeliveryMethod.PROGRESSIVE_HTTP || !v.isUrl() || v.getFormat() != MediaFormat.MPEG_4)
                    continue;
                if (v.getHeight() > 480)
                    continue;
                if (best == null || v.getHeight() > best.getHeight())
                    best = v;
            }
            if (best != null)
                Log.i(TAG, "YouTube download: one file, " + best.getHeight() + "p");
            if (best != null && get(best.getContent(), new File(outPath), true))
                return "FILE\n" + outPath;
            if (sCancel)
                return null;
            // separate: H.264 video at most 480 lines, and AAC (m4a) sound
            VideoStream vbest = null;
            for (VideoStream v : si.getVideoOnlyStreams()) {
                if (v.getDeliveryMethod() != DeliveryMethod.PROGRESSIVE_HTTP || !v.isUrl() || !isMp4ish(v.getFormat()))
                    continue;
                String codec = v.getCodec() == null ? "" : v.getCodec();
                if (!codec.startsWith("avc1") || v.getHeight() > 480)
                    continue;
                if (vbest == null || v.getHeight() > vbest.getHeight())
                    vbest = v;
            }
            AudioStream abest = null;
            for (AudioStream a : si.getAudioStreams()) {
                if (a.getDeliveryMethod() != DeliveryMethod.PROGRESSIVE_HTTP || !a.isUrl() || a.getFormat() != MediaFormat.M4A)
                    continue;
                if (abest == null || a.getAverageBitrate() > abest.getAverageBitrate())
                    abest = a;
            }
            if (vbest == null || abest == null) {
                Log.w(TAG, "YouTube download: no usable streams");
                return null;
            }
            Log.i(TAG, "YouTube download: separate, " + vbest.getHeight() + "p " + vbest.getCodec() + " + " + abest.getAverageBitrate() + " kbps");
            File v = new File(tmpDir, "boz_theater_v.bin"), a = new File(tmpDir, "boz_theater_a.bin");
            if (!get(vbest.getContent(), v, true) || !get(abest.getContent(), a, true))
                return null;
            return "SPLIT\n" + v.getAbsolutePath() + "\n" + a.getAbsolutePath();
        } catch (Throwable e) {
            Log.w(TAG, "YouTube download failed", e);
            return null;
        }
    }
}
