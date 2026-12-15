// macOS zero-dylib trampoline for BOZportable: strips com.apple.quarantine from bundled libraries in lib/ BEFORE dyld loads them,
// preventing "library load disallowed by system policy" even when opened directly instead of via Play.command.
#include <errno.h>
#include <fts.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/xattr.h>
#include <unistd.h>

static void StripQuarantinePath(const char *path)
{
    removexattr(path, "com.apple.quarantine", XATTR_NOFOLLOW);
}

static void StripQuarantineTree(const char *root)
{
    char *paths[2] = { (char *)root, NULL };
    FTS *fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!fts)
    {
        StripQuarantinePath(root);
        return;
    }
    FTSENT *ent = NULL;
    while ((ent = fts_read(fts)) != NULL)
    {
        if (ent->fts_info == FTS_D || ent->fts_info == FTS_F || ent->fts_info == FTS_SL || ent->fts_info == FTS_DEFAULT)
            StripQuarantinePath(ent->fts_path);
    }
    fts_close(fts);
}

int main(int argc, char **argv)
{
    char rawPath[PATH_MAX] = {0};
    uint32_t size = sizeof(rawPath);
    if (_NSGetExecutablePath(rawPath, &size) != 0)
    {
        fprintf(stderr, "BO1Zombies: failed to resolve executable path\n");
        return 1;
    }

    char selfPath[PATH_MAX] = {0};
    if (!realpath(rawPath, selfPath))
        snprintf(selfPath, sizeof(selfPath), "%s", rawPath);

    char gameDir[PATH_MAX] = {0};
    snprintf(gameDir, sizeof(gameDir), "%s", selfPath);
    char *slash = strrchr(gameDir, '/');
    if (slash)
        *slash = '\0';
    else
        snprintf(gameDir, sizeof(gameDir), ".");

    char libDir[PATH_MAX] = {0};
    snprintf(libDir, sizeof(libDir), "%s/lib", gameDir);

    char cmdPath[PATH_MAX] = {0};
    snprintf(cmdPath, sizeof(cmdPath), "%s/Play.command", gameDir);

    // Strip quarantine from the executable, Play.command, and every library in lib/ before dyld maps them.
    StripQuarantinePath(gameDir);
    StripQuarantinePath(selfPath);
    StripQuarantinePath(cmdPath);
    StripQuarantineTree(libDir);

    setenv("BO1_GAME_DIR", gameDir, 1);
    setenv("BO1_EXE_PATH", selfPath, 1);

    char mvkPath[PATH_MAX] = {0};
    snprintf(mvkPath, sizeof(mvkPath), "%s/libMoltenVK.dylib", libDir);
    if (access(mvkPath, R_OK) == 0)
        setenv("SDL_VULKAN_LIBRARY", mvkPath, 0);

    char realExe[PATH_MAX] = {0};
    snprintf(realExe, sizeof(realExe), "%s/BO1Zombies", libDir);

    char **childArgv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!childArgv)
        return 1;
    childArgv[0] = selfPath;
    for (int i = 1; i < argc; ++i)
        childArgv[i] = argv[i];
    childArgv[argc] = NULL;

    execv(realExe, childArgv);
    fprintf(stderr, "BO1Zombies: failed to launch %s: %s\n", realExe, strerror(errno));
    free(childArgv);
    return 127;
}
