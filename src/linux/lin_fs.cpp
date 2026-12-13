#define _FILE_OFFSET_BITS 64
#include <string>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>

static bool PathExists(const std::string& p) {
    struct stat64 st{};
    return stat64(p.c_str(), &st) == 0;
}

std::string Lin_ResolveCaseInsensitivePath(const char* rawPath) {
    if (!rawPath || !*rawPath) return "";

    std::string normalized(rawPath);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');

    if (PathExists(normalized)) {
        return normalized;
    }

    std::string current = (!normalized.empty() && normalized[0] == '/') ? "/" : ".";
    size_t pos = (!normalized.empty() && normalized[0] == '/') ? 1 : 0;

    while (pos < normalized.size()) {
        size_t next = normalized.find('/', pos);
        std::string segment = (next == std::string::npos)
            ? normalized.substr(pos)
            : normalized.substr(pos, next - pos);
        pos = (next == std::string::npos) ? normalized.size() : next + 1;

        if (segment.empty() || segment == ".") continue;
        if (segment == "..") {
            current += "/..";
            continue;
        }

        std::string exactCandidate = (current == "/") ? ("/" + segment) : (current + "/" + segment);
        if (PathExists(exactCandidate)) {
            current = exactCandidate;
            continue;
        }

        DIR* dir = opendir(current.c_str());
        if (!dir) {
            current = exactCandidate;
            continue;
        }

        std::string matched;
        while (struct dirent64* ent = readdir64(dir)) {
            if (strcasecmp(ent->d_name, segment.c_str()) == 0) {
                matched = ent->d_name;
                break;
            }
        }
        closedir(dir);

        if (!matched.empty()) {
            current = (current == "/") ? ("/" + matched) : (current + "/" + matched);
        } else {
            current = exactCandidate;
        }
    }

    return current;
}

extern "C" FILE* Lin_FOpen(const char* path, const char* mode) {
    std::string resolved = Lin_ResolveCaseInsensitivePath(path);
    return fopen(resolved.c_str(), mode);
}

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <universal/mem_userhunk.h>

bool g_allowMature = true;

void Sys_Mkdir(const char* path) {
    if (!path || !*path) return;
    std::string resolved = Lin_ResolveCaseInsensitivePath(path);
    mkdir(resolved.c_str(), 0755);
}

char* Sys_Cwd() {
    static char cwd[4096];
    if (!getcwd(cwd, sizeof(cwd))) {
        cwd[0] = '.';
        cwd[1] = '\0';
    }
    return cwd;
}

const char* Sys_DefaultCDPath() {
    return "";
}

char* Sys_DefaultInstallPath() {
    return Sys_Cwd();
}

int Sys_DirectoryHasContents(const char* directory) {
    if (!directory || !*directory) return 0;
    std::string resolved = Lin_ResolveCaseInsensitivePath(directory);
    DIR* dir = opendir(resolved.c_str());
    if (!dir) return 0;
    struct dirent64* ent;
    int has = 0;
    while ((ent = readdir64(dir)) != nullptr) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            has = 1;
            break;
        }
    }
    closedir(dir);
    return has;
}

HunkUser** Sys_ListFiles(char* directory, char* extension, char* filter, int* numfiles, int wantsubs) {
    (void)filter;
    if (numfiles) *numfiles = 0;
    if (!directory || !*directory) return nullptr;

    std::string resolved = Lin_ResolveCaseInsensitivePath(directory);
    DIR* dir = opendir(resolved.c_str());
    if (!dir) return nullptr;

    bool wantDirsOnly = (extension && strcmp(extension, "/") == 0);
    size_t extLen = (extension && !wantDirsOnly) ? strlen(extension) : 0;

    std::vector<std::string> matches;
    struct dirent64* ent;
    while ((ent = readdir64(dir)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;

        std::string full = resolved + "/" + ent->d_name;
        struct stat64 st{};
        if (stat64(full.c_str(), &st) != 0) continue;
        bool isDir = S_ISDIR(st.st_mode);

        if (wantDirsOnly) {
            if (!isDir) continue;
        } else {
            if (isDir && !wantsubs) continue;
            if (extLen > 0) {
                size_t nameLen = strlen(ent->d_name);
                if (nameLen < extLen || strcasecmp(ent->d_name + nameLen - extLen, extension) != 0) {
                    continue;
                }
            }
        }
        matches.emplace_back(ent->d_name);
    }
    closedir(dir);

    if (matches.empty()) return nullptr;

    HunkUser* user = Hunk_UserCreate(0x20000, HU_SCHEME_DEFAULT, 0, nullptr, "Sys_ListFiles", 3);
    // one pointer per name, plus the hunk user in front and the terminator. This was 4 * count + 8 bytes (32-bit
    // pointers): on 64-bit the names copied next overwrote the end of the list, so some files were never seen - on a
    // Mac, a handful of .iwd files (iw_02 holds the zombies' character textures: white Nikolai, white barrels).
    auto** list = static_cast<HunkUser**>(
        Hunk_UserAlloc(user, static_cast<int>(sizeof(HunkUser *) * (matches.size() + 2)), alignof(HunkUser *), nullptr));
    *list++ = user;
    for (size_t i = 0; i < matches.size(); ++i) {
        list[i] = reinterpret_cast<HunkUser*>(Hunk_CopyString(user, matches[i].c_str()));
    }
    list[matches.size()] = nullptr;
    if (numfiles) *numfiles = static_cast<int>(matches.size());
    return list;
}

char* Win_GetLanguage() {
    static char lang[] = "english";
    return lang;
}

char* Win_LocalizeRef(const char* ref) {
    return const_cast<char*>(ref ? ref : "");
}

#include <fcntl.h>
#include <mutex>
#include <unordered_set>
#include <cerrno>

struct LinFileHandle {
    int fd;
};

struct LinOverlapped {
    uintptr_t Internal;
    uintptr_t InternalHigh;
    uint32_t  Offset;
    uint32_t  OffsetHigh;
    void*     hEvent;
};

static std::mutex g_fileHandleMutex;
static std::unordered_set<void*> g_fileHandles;

extern "C" uint32_t Lin_GetFileAttributesA(const char* path) {
    if (!path || !*path) return 0xFFFFFFFFu;
    std::string resolved = Lin_ResolveCaseInsensitivePath(path);
    struct stat64 st{};
    if (stat64(resolved.c_str(), &st) != 0) return 0xFFFFFFFFu;
    return S_ISDIR(st.st_mode) ? 0x10u : 0x80u;
}

extern "C" void* Lin_CreateFileA(const char* name, uint32_t access, uint32_t share, void* sec, uint32_t disp, uint32_t flags, void* tmpl) {
    (void)share; (void)sec; (void)flags; (void)tmpl;
    if (!name || !*name) return reinterpret_cast<void*>(static_cast<intptr_t>(-1));

    std::string resolved = Lin_ResolveCaseInsensitivePath(name);

    bool wantRead  = (access & 0x80000000u) != 0;
    bool wantWrite = (access & 0x40000000u) != 0;
    int oflags = (wantRead && wantWrite) ? O_RDWR : (wantWrite ? O_WRONLY : O_RDONLY);

    switch (disp) {
        case 1: oflags |= O_CREAT | O_EXCL; break;  // CREATE_NEW
        case 2: oflags |= O_CREAT | O_TRUNC; break; // CREATE_ALWAYS
        case 3: break;                              // OPEN_EXISTING
        case 4: oflags |= O_CREAT; break;           // OPEN_ALWAYS
        case 5: oflags |= O_TRUNC; break;           // TRUNCATE_EXISTING
        default: break;
    }

    int fd = open(resolved.c_str(), oflags, 0644);
    if (fd < 0) {
        return reinterpret_cast<void*>(static_cast<intptr_t>(-1));
    }

    auto* fh = new LinFileHandle{ fd };
    {
        std::lock_guard<std::mutex> lock(g_fileHandleMutex);
        g_fileHandles.insert(fh);
    }
    return fh;
}

static LinFileHandle* LookupFileHandle(void* h) {
    if (!h || h == reinterpret_cast<void*>(static_cast<intptr_t>(-1))) return nullptr;
    std::lock_guard<std::mutex> lock(g_fileHandleMutex);
    return g_fileHandles.count(h) ? static_cast<LinFileHandle*>(h) : nullptr;
}

extern "C" uint32_t Lin_GetFileSize(void* h, uint32_t* high) {
    LinFileHandle* fh = LookupFileHandle(h);
    if (!fh) {
        if (high) *high = 0;
        return 0xFFFFFFFFu;
    }
    struct stat64 st{};
    if (fstat64(fh->fd, &st) != 0) {
        if (high) *high = 0;
        return 0xFFFFFFFFu;
    }
    uint64_t sz = static_cast<uint64_t>(st.st_size);
    if (high) *high = static_cast<uint32_t>(sz >> 32);
    return static_cast<uint32_t>(sz & 0xFFFFFFFFu);
}

extern "C" uint32_t Lin_SetFilePointer(void* h, long dist, long* distHigh, uint32_t method) {
    LinFileHandle* fh = LookupFileHandle(h);
    if (!fh) return 0xFFFFFFFFu;
    int whence = (method == 1) ? SEEK_CUR : ((method == 2) ? SEEK_END : SEEK_SET);
    int64_t offset = static_cast<int64_t>(dist);
    if (distHigh) {
        offset = (static_cast<int64_t>(*distHigh) << 32) | static_cast<uint32_t>(dist);
    }
    off_t res = lseek(fh->fd, static_cast<off_t>(offset), whence);
    if (res < 0) return 0xFFFFFFFFu;
    if (distHigh) *distHigh = static_cast<long>(static_cast<int64_t>(res) >> 32);
    return static_cast<uint32_t>(static_cast<uint64_t>(res) & 0xFFFFFFFFu);
}

extern "C" int Lin_ReadFile(void* h, void* buf, uint32_t bytes, uint32_t* readOut, void* ovRaw) {
    if (readOut) *readOut = 0;
    LinFileHandle* fh = LookupFileHandle(h);
    if (!fh || !buf) return 0;

    ssize_t total = 0;
    if (ovRaw) {
        auto* ov = static_cast<LinOverlapped*>(ovRaw);
        off_t off = static_cast<off_t>((static_cast<uint64_t>(ov->OffsetHigh) << 32) | ov->Offset);
        while (static_cast<uint32_t>(total) < bytes) {
            ssize_t n = pread(fh->fd, static_cast<char*>(buf) + total, bytes - static_cast<uint32_t>(total), off + total);
            if (n < 0) {
                if (errno == EINTR) continue;
                return 0;
            }
            if (n == 0) break;
            total += n;
        }
    } else {
        while (static_cast<uint32_t>(total) < bytes) {
            ssize_t n = read(fh->fd, static_cast<char*>(buf) + total, bytes - static_cast<uint32_t>(total));
            if (n < 0) {
                if (errno == EINTR) continue;
                return 0;
            }
            if (n == 0) break;
            total += n;
        }
    }
    if (readOut) *readOut = static_cast<uint32_t>(total);
    return 1;
}

extern "C" int Lin_ReadFileEx(void* h, void* buf, uint32_t bytes, void* ovRaw, void (__stdcall *cb)(uint32_t, uint32_t, void*)) {
    uint32_t bytesRead = 0;
    int ok = Lin_ReadFile(h, buf, bytes, &bytesRead, ovRaw);
    if (!ok) return 0;
    if (cb) {
        cb(bytesRead == 0 ? 38u : 0u, bytesRead, ovRaw);
    }
    return 1;
}

extern "C" int Lin_WriteFile(void* h, const void* buf, uint32_t bytes, uint32_t* writtenOut, void* ovRaw) {
    if (writtenOut) *writtenOut = 0;
    LinFileHandle* fh = LookupFileHandle(h);
    if (!fh || !buf) return 0;
    (void)ovRaw;
    ssize_t n = write(fh->fd, buf, bytes);
    if (n < 0) return 0;
    if (writtenOut) *writtenOut = static_cast<uint32_t>(n);
    return 1;
}

extern "C" int Lin_CloseHandle(void* h) {
    if (!h || h == reinterpret_cast<void*>(static_cast<intptr_t>(-1))) return 0;
    LinFileHandle* fh = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_fileHandleMutex);
        auto it = g_fileHandles.find(h);
        if (it != g_fileHandles.end()) {
            fh = static_cast<LinFileHandle*>(*it);
            g_fileHandles.erase(it);
        }
    }
    if (fh) {
        close(fh->fd);
        delete fh;
    }
    return 1;
}
