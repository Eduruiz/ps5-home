// The PS5 Home tile in the Media tab: an app with no executable, a
// param.json of the Media category (applicationCategoryType 65536) whose
// deeplinkUri the console opens in its own browser, and an icon. Registered
// through sceAppInstUtil, as ps5-web-file-manager (owendswang) and
// PS5-Download-Manager (jpemendonca) do.

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "launcher.h"
#include "util.h"

#ifdef __PROSPERO__
#include <ps5/kernel.h>

#include "launcher_icon.h"

#define TITLE_ID "PSHM00001"
#define APP_DIR "/user/app/" TITLE_ID

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallAll(void *);

// Writes path only when its content differs; *changed is set when it did,
// *existed tells whether there was a file before.
static int write_if_changed(const char *path, const void *data, size_t len, int *changed, int *existed) {
  static char old[256 * 1024];
  FILE *f = fopen(path, "rb");
  if (existed) *existed = f != NULL;
  if (f) {
    size_t n = fread(old, 1, sizeof(old), f);
    fclose(f);
    if (n == len && !memcmp(old, data, len)) return 0;
  }
  f = fopen(path, "wb");
  if (!f) return -1;
  int ok = fwrite(data, 1, len, f) == len;
  if (fclose(f)) ok = 0;
  if (ok) *changed = 1;
  return ok ? 0 : -1;
}

// An installed tile keeps the link it was installed with: a new param.json
// (another port) is taken only after an uninstall.
static void unregister_app(void) {
  uint32_t handle;
  int (*uninstall)(const char *) = NULL;
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    uninstall = (int (*)(const char *))kernel_dynlib_resolve(-1, handle, "Sx4TTyrQccE");
  if (uninstall) log_step("launcher: old tile removed (0x%08x)", (unsigned)uninstall(TITLE_ID));
}

static int register_app(void) {
  uint32_t handle;
  int (*install_title_dir)(const char *, const char *, void *) = NULL;
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    install_title_dir = (void *)kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
  if (install_title_dir) return install_title_dir(TITLE_ID, "/user/app/", NULL);
  return sceAppInstUtilAppInstallAll(NULL);
}

int launcher_install(int port) {
  char link[64];
  if (port == 80) snprintf(link, sizeof(link), "http://127.0.0.1/");
  else snprintf(link, sizeof(link), "http://127.0.0.1:%d/", port);
  char param[512];
  int len = snprintf(param, sizeof(param),
                     "{\n"
                     "  \"applicationCategoryType\": 65536,\n"
                     "  \"titleId\": \"%s\",\n"
                     "  \"deeplinkUri\": \"%s\",\n"
                     "  \"localizedParameters\": {\n"
                     "    \"defaultLanguage\": \"en-US\",\n"
                     "    \"en-US\": { \"titleName\": \"PS5 Home\" }\n"
                     "  }\n"
                     "}\n",
                     TITLE_ID, link);
  if (mkdir_p(APP_DIR "/sce_sys")) {
    log_step("launcher: cannot create %s: %s", APP_DIR, strerror(errno));
    return -1;
  }
  int changed = 0, param_changed = 0, param_existed = 0;
  if (write_if_changed(APP_DIR "/sce_sys/param.json", param, (size_t)len, &param_changed, &param_existed) ||
      write_if_changed(APP_DIR "/sce_sys/icon0.png", launcher_icon, launcher_icon_len, &changed, NULL)) {
    log_step("launcher: cannot write the tile: %s", strerror(errno));
    return -1;
  }
  // Registered on every start, as PS5-Download-Manager does: a tile removed
  // from the home screen comes back even with its files in place.
  log_step("launcher: registering the tile");
  int err = sceAppInstUtilInitialize();
  log_step("launcher: initialized (0x%08x)", (unsigned)err);
  if (!err && param_changed && param_existed) unregister_app();
  if (!err) err = register_app();
  if (err) {
    log_step("launcher: registering the tile failed (0x%08x)", (unsigned)err);
    return -1;
  }
  log_step("launcher: tile %s (opens %s)", changed || param_changed ? "installed" : "checked", link);
  return 0;
}

#else

int launcher_install(int port) {
  (void)port;
  return 0;
}

#endif
