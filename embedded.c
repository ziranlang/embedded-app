#ifdef __EMSCRIPTEN__
#include "platform/web/service.h"
#else
#include "services.h"
#endif
#include "zx/heap.h"
#ifdef ZIRAN_GUEST_PROFILE
#include "zx/guest.h"
#endif
#include "zx/image.h"
#include "zx/json.h"
#include "zx/lua_ops.h"
#include "zx/sha256.h"
#ifdef _WIN32
#include "platform/windows/host.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define IMAGE_LIMIT (64u * 1024u * 1024u)
#define WIRE_LIMIT (1024u * 1024u)
#define IMAGE_TOKENS 8192u
#define IDENTITY_LIMIT 63u
#define NAME_LIMIT 128u
#define ICON_LIMIT 4096u
#define TAKEN_LIMIT 256u
#define PATH_LIMIT 4096u
#define GRANT_LIMIT 8u
#define GRANT_NAME_LIMIT 64u
#define APP_PROTOCOL 0x41505031

typedef struct Bundle Bundle;

struct Bundle {
  Bundle *next;
  uint32_t image;
  char digest[65], scope[48];
  uint32_t *resources;
};

typedef struct {
  Bundle *bundles;
  unsigned next_instance, next_external;
} Host;

typedef struct {
  ZxRuntime *parent;
  ZxRuntime child;
#ifdef ZIRAN_GUEST_PROFILE
  ZxGuest *guest;
#endif
  Bundle *bundle;
  ZxValue owner, broker, images, view, command;
  char prefix[48], scope[48];
  int folder;
  double x, y, width, height;
  unsigned generation;
  int closed, busy;
} Embedded;

static ZxValue field(ZxRuntime *r, ZxValue object, const char *name) {
  return object.type == ZX_OBJECT ? zx_get(r, object, zx_utf8(r, name)) : zx_void();
}

static int equals(ZxValue value, const char *text) {
  if (value.type != ZX_STRING || value.heap->length != strlen(text)) {
    return 0;
  }
  for (size_t i = 0; i < value.heap->length; i++) {
    if (value.heap->text[i] != (unsigned char)text[i]) {
      return 0;
    }
  }
  return 1;
}

static ZxValue text_copy(ZxRuntime *r, ZxValue value) {
  // Lua strings contain UTF-8 bytes. Decoding allocates in the destination
  // runtime, but ASCII and ordinary text still need an independent copy.
  ZxValue text = zx_lua_text(r, value);
  if (text.heap != value.heap) {
    return text;
  }
  return zx_string(r, value.heap->text, value.heap->length);
}

static int message(ZxValue value) {
  return value.type == ZX_STRING && value.heap->length <= WIRE_LIMIT;
}

static ZxValue broker_call(ZxRuntime *r, ZxValue name, ZxValue request) {
  Embedded *app = r->host;
  if (app->closed || app->broker.type != ZX_FUNCTION || !message(request)) {
    return zx_void();
  }
  ZxValue args[] = {text_copy(app->parent, name), text_copy(app->parent, request)};
  ZxValue reply;
  int ok = zx_protected_call(app->parent, app->broker, args, 2, &reply);
  zx_raise_runtime(r);
  return !app->closed && ok && message(reply) ? text_copy(r, reply) : zx_void();
}

static void quiet(void *host, const char *text, size_t length) {
  (void)host;
  (void)text;
  (void)length;
}

static double now(void *host) {
  ZxRuntime *r = ((Embedded *)host)->parent;
  if (r->now) {
    return r->now(r->host);
  }
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts)) {
    zx_error("cannot read the realtime clock");
  }
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000;
}

static int random_bytes(void *host, unsigned char *bytes, size_t length) {
  ZxRuntime *r = ((Embedded *)host)->parent;
  return r->random_bytes && r->random_bytes(r->host, bytes, length);
}

static ZxValue prefixed(ZxRuntime *r, Embedded *app, ZxValue value) {
  if (value.type != ZX_STRING || !value.heap->length) {
    return value;
  }
  size_t prefix = strlen(app->prefix);
  size_t length = value.heap->length + prefix;
  ZxValue out = zx_heap_value(r, ZX_STRING, length);
  for (size_t i = 0; i < prefix; i++) {
    out.heap->text[i] = (unsigned char)app->prefix[i];
  }
  memcpy(out.heap->text + prefix, value.heap->text,
         value.heap->length * sizeof *value.heap->text);
  return out;
}

static double coordinate(ZxRuntime *r, ZxValue object, const char *key) {
  ZxValue value = field(r, object, key);
  return value.type == ZX_NUMBER && isfinite(value.number) ? value.number : 0;
}

static ZxValue rectangle(ZxRuntime *r, double x, double y, double width,
                         double height) {
  ZxValue keys[] = {zx_utf8(r, "width"), zx_utf8(r, "height"), zx_utf8(r, "x"),
                    zx_utf8(r, "y")};
  ZxValue values[] = {zx_number(width), zx_number(height), zx_number(x), zx_number(y)};
  return zx_object(r, keys, values, 4);
}

static ZxValue viewport(ZxRuntime *r) {
  Embedded *app = r->host;
  return rectangle(r, 0, 0, app->width, app->height);
}

static char *target(ZxRuntime *r, Embedded *app, const char *id) {
  return zx_to_utf8(r, prefixed(r, app, zx_utf8(r, id)));
}

static ZxValue bounds(ZxRuntime *r, const char *id) {
  Embedded *app = r->host;
  ZxRuntime *parent = app->parent;
  if (app->closed || !parent->bounds) {
    return zx_void();
  }
  char *key = target(r, app, id);
  ZxValue box = parent->bounds(parent, key);
  free(key);
  if (box.type != ZX_OBJECT) {
    return zx_void();
  }
  return rectangle(r, coordinate(parent, box, "x") - app->x,
                   coordinate(parent, box, "y") - app->y,
                   coordinate(parent, box, "width"), coordinate(parent, box, "height"));
}

static void focus(ZxRuntime *r, const char *id, int caret, int has_caret) {
  Embedded *app = r->host;
  if (app->closed || !app->parent->focus) {
    return;
  }
  char *key = target(r, app, id);
  app->parent->focus(app->parent, key, caret, has_caret);
  free(key);
}

#ifdef ZIRAN_GUEST_PROFILE
ZxGuest *zx_guest_state(ZxRuntime *r) {
  return r->call_service == broker_call ? ((Embedded *)r->host)->guest : NULL;
}
#endif

static void dispose_child(Embedded *app) {
#ifdef ZIRAN_GUEST_PROFILE
  zx_guest_cancel(app->guest, &app->child);
#endif
  zx_dispose(&app->child);
#ifdef ZIRAN_GUEST_PROFILE
  /* Disposal drops suspended tasks and their saved return addresses. */
  zx_guest_release(app->guest);
  app->guest = NULL;
#endif
}

static void dispose(void *opaque) {
  Embedded *app = opaque;
  if (!app->closed) {
    dispose_child(app);
  }
  if (app->folder >= 0) {
    close(app->folder);
  }
  free(app);
}

static const ZxClass embedded_class = {.name = "EmbeddedApp", .finalize = dispose};

static void discard(Embedded *app) {
  app->closed = 1;
  app->broker = zx_void();
  dispose_child(app);
  if (app->folder >= 0) {
    close(app->folder);
    app->folder = -1;
  }
  app->owner.heap->items[0] = zx_void();
}

static int call_child(Embedded *app, ZxValue function, const ZxValue *args,
                      size_t count, ZxValue *result) {
#ifdef ZIRAN_GUEST_PROFILE
  zx_guest_boundary(app->guest, &app->child, 0);
#endif
  app->busy = 1;
  int ok = zx_protected_call(&app->child, function, args, count, result);
  app->busy = 0;
  /* A broker may close its caller. Only the protected call can release the
     child stack, even when the guest throws after the broker returns. */
  if (app->closed) {
    discard(app);
    ok = 0;
  }
  zx_raise_runtime(app->parent);
  return ok;
}

static int arity(ZxRuntime *r, ZxValue fn) {
  return fn.type == ZX_FUNCTION && fn.heap->builtin == ZX_HEAP_CLOSURE
             ? (int)r->program.functions[fn.heap->function].arity
             : -1;
}

static ZxValue root_export(ZxRuntime *r, const char *key) {
  ZxModule *module = &r->program.modules[r->program.root];
  for (uint32_t i = 0; i < module->export_count; i++) {
    ZxExport *entry = &module->exports[i];
    if (equals(r->program.strings[entry->name], key)) {
      return module->globals[entry->slot];
    }
  }
  return zx_void();
}

static ZxValue initialize(ZxRuntime *r, ZxValue self, const ZxValue *args,
                          size_t count) {
  (void)self;
  (void)args;
  (void)count;
  zx_initialize(r);
  return zx_void();
}

static ZxValue project(Embedded *, ZxValue, ZxValue, unsigned);

static void keep_result(Embedded *app, ZxValue value) {
  if (value.type != ZX_OBJECT && value.type != ZX_ARRAY) {
    return;
  }
  ZxRuntime *child = &app->child;
  if (child->retained.type != ZX_ARRAY) {
    child->retained = zx_array(child, NULL, 0);
  }
  zx_set(child, child->retained, zx_number(child->retained.heap->length), value);
}

static ZxValue copy_event(Embedded *app, ZxValue value, unsigned depth) {
  ZxRuntime *r = &app->child;
  if (depth > 32) {
    return zx_void();
  }
  if (value.type == ZX_STRING) {
    return text_copy(r, value);
  }
  if (value.type == ZX_ARRAY) {
    ZxValue out = zx_array(r, NULL, 0);
    for (size_t i = 0; i < value.heap->length; i++) {
      zx_set(r, out, zx_number(i), copy_event(app, value.heap->items[i], depth + 1));
    }
    return out;
  }
  if (value.type == ZX_OBJECT) {
    ZxValue out = zx_object(r, NULL, NULL, 0);
    for (size_t i = 0; i < value.heap->length; i++) {
      ZxValue key = value.heap->keys[i], item = value.heap->items[i];
      if (!depth && item.type == ZX_NUMBER) {
        if (equals(key, "clientX")) {
          item.number -= app->x;
        }
        if (equals(key, "clientY")) {
          item.number -= app->y;
        }
      }
      zx_set(r, out, text_copy(r, key), copy_event(app, item, depth + 1));
    }
    return out;
  }
  return value.type <= ZX_BOOLEAN || value.type == ZX_NULL ? value : zx_void();
}

static ZxValue callback(ZxRuntime *r, ZxValue self, const ZxValue *args, size_t count) {
  (void)r;
  ZxValue *captures = self.heap->items;
  Embedded *app = zx_userdata_data(captures[0], &embedded_class);
  if (app->closed || app->busy || captures[1].number != app->generation) {
    return zx_void();
  }
  ZxValue fn = app->child.retained.heap->items[(size_t)captures[2].number];
  ZxValue event = count ? copy_event(app, args[0], 0) : zx_void();
  ZxValue result;
  size_t forwarded = arity(&app->child, fn) == 0 ? 0 : count != 0;
  if (!call_child(app, fn, &event, forwarded, &result)) {
    return zx_void();
  }
#ifdef ZIRAN_GUEST_PROFILE
  /* Rendering also invokes projected closures. Only actual input opens the gate. */
  if (equals(captures[3], "onClick") || equals(captures[3], "onInput") ||
      equals(captures[3], "onChange") || equals(captures[3], "onKeyDown") ||
      equals(captures[3], "onPointerDown")) {
    zx_guest_boundary(app->guest, &app->child, 1);
  }
#endif
  keep_result(app, result);
  ZxValue projected = project(app, result, captures[3], 0);
  return app->closed ? zx_void() : projected;
}

static int uint32_index(ZxValue value, uint32_t limit) {
  return value.type == ZX_NUMBER && value.number >= 0 && value.number < limit &&
         floor(value.number) == value.number;
}

static ZxValue image_key(ZxRuntime *r, ZxValue token) {
  char key[16];
  snprintf(key, sizeof key, "%u", (unsigned)token.number);
  return zx_utf8(r, key);
}

static ZxValue project_resource(Embedded *app, ZxValue value, ZxValue index) {
  ZxProgram *p = &app->child.program;
  if (!uint32_index(index, p->resource_count)) {
    return zx_void();
  }
  size_t source = (size_t)index.number;
  ZxResource *resource = &p->resources[source];
  if (resource->value.heap != value.heap || strncmp(resource->mime, "image/", 6)) {
    return zx_void();
  }
  uint32_t *destination = &app->bundle->resources[source];
  if (*destination == UINT32_MAX) {
    unsigned char *bytes = malloc(resource->length ? resource->length : 1);
    if (!bytes) {
      zx_error("out of memory");
    }
    memcpy(bytes, resource->bytes, resource->length);
    *destination =
        zx_resource_append(app->parent, resource->mime, bytes, resource->length);
  }
  return zx_resource(app->parent, *destination);
}

static ZxValue evaluate_prop(ZxRuntime *r, ZxValue value) {
  if (value.type != ZX_FUNCTION) {
    return value;
  }
  ZxValue result;
  return zx_protected_call(r, value, NULL, 0, &result) ? result : zx_void();
}

static int resolve_image(ZxRuntime *r, ZxValue element) {
  ZxRoots root = {.parent = r->roots, .values = &element, .count = 1};
  r->roots = &root;
  ZxValue props = field(r, element, "props");
  ZxValue when = field(r, props, "when");
  if (when.type != ZX_VOID && !zx_truth(evaluate_prop(r, when))) {
    r->roots = root.parent;
    return 0;
  }
  ZxValue source = evaluate_prop(r, field(r, props, "src"));
  if (source.type != ZX_VOID) {
    zx_set(r, props, zx_utf8(r, "when"), zx_boolean(1));
    zx_set(r, props, zx_utf8(r, "src"), source);
  }
  r->roots = root.parent;
  return source.type != ZX_VOID;
}

static ZxValue project(Embedded *app, ZxValue value, ZxValue property, unsigned depth) {
  if (depth > 128) {
    zx_error("embedded view is too deep");
  }
  ZxRuntime *r = app->parent, *child = &app->child;
  if (value.type == ZX_FUNCTION) {
    ZxValue index = zx_number(child->retained.heap->length);
    zx_set(child, child->retained, index, value);
    ZxValue captures[] = {app->owner, zx_number(app->generation), index, property};
    return zx_native_closure(r, callback, captures, 4);
  }
  if (value.type == ZX_STRING) {
    ZxValue out = text_copy(r, value);
    if (equals(property, "id") || equals(property, "htmlFor") ||
        equals(property, "popoverAnchor") || equals(property, "name")) {
      out = prefixed(r, app, out);
    }
    return out;
  }
  /* An image property can call back into the guest and close it. Check for
     that before touching another item or even the old container length. */
  if (value.type == ZX_ARRAY) {
    ZxValue out = zx_array(r, NULL, 0);
    ZxRoots root = {.parent = r->roots, .values = &out, .count = 1};
    r->roots = &root;
    for (size_t i = 0; !app->closed && i < value.heap->length; i++) {
      zx_set(r, out, zx_number(i),
             project(app, value.heap->items[i], zx_void(), depth + 1));
    }
    r->roots = root.parent;
    return out;
  }
  if (value.type == ZX_OBJECT) {
    ZxValue token = field(child, value, "__ziranImage");
    if (token.type != ZX_VOID) {
      return equals(property, "src") && uint32_index(token, IMAGE_TOKENS)
                 ? zx_get(r, app->images, image_key(r, token))
                 : zx_void();
    }
    ZxValue resource = field(child, value, "__ziranResource");
    if (resource.type != ZX_VOID) {
      return project_resource(app, value, resource);
    }
    if (equals(field(child, value, "tag"), "window")) {
      zx_error("embedded views must render a fragment");
    }
    ZxValue held[] = {zx_object(r, NULL, NULL, 0), zx_void()};
    ZxRoots root = {.parent = r->roots, .values = held, .count = 2};
    r->roots = &root;
    for (size_t i = 0; !app->closed && i < value.heap->length; i++) {
      held[1] = text_copy(r, value.heap->keys[i]);
      zx_set(r, held[0], held[1],
             project(app, value.heap->items[i], held[1], depth + 1));
    }
    int image = !app->closed && equals(field(r, held[0], "tag"), "img");
    int shown = !image || resolve_image(r, held[0]);
    r->roots = root.parent;
    return shown ? held[0] : zx_void();
  }
  return value.type <= ZX_BOOLEAN || value.type == ZX_NULL ? value : zx_void();
}

static ZxValue view(ZxRuntime *r, ZxValue self, const ZxValue *args, size_t count) {
  Embedded *app = zx_userdata_data(self.heap->items[0], &embedded_class);
  if (app->closed || app->busy || count != 1 || args[0].type != ZX_OBJECT) {
    return zx_void();
  }
  app->x = coordinate(r, args[0], "x");
  app->y = coordinate(r, args[0], "y");
  app->width = fmax(0, coordinate(r, args[0], "width"));
  app->height = fmax(0, coordinate(r, args[0], "height"));
  app->generation++;
  app->child.retained = zx_array(&app->child, NULL, 0);
  ZxValue result;
  if (!call_child(app, app->view, NULL, 0, &result)) {
    return zx_void();
  }
  keep_result(app, result);
  ZxValue projected = project(app, result, zx_void(), 0);
  if (app->closed) {
    return zx_void();
  }
  ZxValue scope_key = zx_utf8(r, "data-ziran-scope"), scope = zx_utf8(r, app->scope);
  ZxValue keys[] = {zx_utf8(r, "tag"), zx_utf8(r, "props"), zx_utf8(r, "children")};
  ZxValue values[] = {zx_utf8(r, "div"), zx_object(r, &scope_key, &scope, 1),
                      zx_array(r, &projected, 1)};
  return zx_object(r, keys, values, 3);
}

static ZxValue command(ZxRuntime *r, ZxValue self, const ZxValue *args, size_t count) {
  Embedded *app = zx_userdata_data(self.heap->items[0], &embedded_class);
  if (app->closed || app->busy || app->command.type == ZX_VOID || count != 1 ||
      !message(args[0])) {
    return zx_void();
  }
  ZxValue result, request = text_copy(&app->child, args[0]);
  return call_child(app, app->command, &request, 1, &result) && message(result)
             ? text_copy(r, result)
             : zx_void();
}

static ZxValue grant_image(ZxRuntime *r, ZxValue self, const ZxValue *args,
                           size_t count) {
  Embedded *app = zx_userdata_data(self.heap->items[0], &embedded_class);
  if (app->closed || count != 2 || !uint32_index(args[0], IMAGE_TOKENS)) {
    return zx_boolean(0);
  }
  ZxValue image = args[1];
  if (image.type != ZX_VOID) {
    ZxValue handle = field(r, image, "__ziranImage");
    if (handle.type == ZX_VOID) {
      ZxValue index = field(r, image, "__ziranResource");
      if (!uint32_index(index, r->program.resource_count) ||
          strcmp(r->program.resources[(uint32_t)index.number].mime, "image/png")) {
        return zx_boolean(0);
      }
      image = zx_resource(r, (uint32_t)index.number);
    } else if (!uint32_index(handle, INT_MAX) ||
               !zx_image_provider_for(r, (int)handle.number)) {
      return zx_boolean(0);
    }
  }
  zx_set(r, app->images, image_key(r, args[0]), image);
  return zx_boolean(1);
}

static ZxValue close_app(ZxRuntime *r, ZxValue self, const ZxValue *args,
                         size_t count) {
  (void)r;
  (void)args;
  (void)count;
  Embedded *app = zx_userdata_data(self.heap->items[0], &embedded_class);
  if (!app->closed) {
    app->closed = 1;
#ifdef ZIRAN_GUEST_PROFILE
    zx_guest_cancel(app->guest, &app->child);
#endif
    if (!app->busy) {
      discard(app);
    }
  }
  return zx_void();
}

static Bundle *find_bundle(Host *host, uint32_t image, const char *digest) {
  for (Bundle *bundle = host->bundles; bundle; bundle = bundle->next) {
    if (bundle->image == image && !strcmp(bundle->digest, digest)) {
      return bundle;
    }
  }
  return NULL;
}

static Bundle *bundle(Host *host, Embedded *app, uint32_t image, const char *digest) {
  Bundle *found = find_bundle(host, image, digest);
  if (found) {
    return found;
  }
  Bundle *entry = calloc(1, sizeof *entry);
  if (!entry) {
    zx_error("out of memory");
  }
  entry->image = image;
  snprintf(entry->digest, sizeof entry->digest, "%s", digest);
  snprintf(entry->scope, sizeof entry->scope, "%s", app->scope);
  entry->next = host->bundles;
  host->bundles = entry;
  uint32_t count = app->child.program.resource_count;
  if (count) {
    entry->resources = malloc((size_t)count * sizeof *entry->resources);
    if (!entry->resources) {
      zx_error("out of memory");
    }
    for (uint32_t i = 0; i < count; i++) {
      entry->resources[i] = UINT32_MAX;
    }
  }
  ZxValue style = app->child.styles;
  if (style.type == ZX_ARRAY) {
    ZxRuntime *r = app->parent;
    if (r->styles.type != ZX_ARRAY) {
      r->styles = zx_array(r, NULL, 0);
    }
    for (size_t i = 0; i < style.heap->length; i++) {
      ZxValue keys[] = {zx_utf8(r, "scope"), zx_utf8(r, "css")};
      ZxValue values[] = {zx_utf8(r, app->scope), text_copy(r, style.heap->items[i])};
      zx_set(r, r->styles, zx_number(r->styles.heap->length),
             zx_object(r, keys, values, 2));
    }
  }
  return entry;
}

static int identifier(ZxValue value) {
  if (value.type != ZX_STRING || !value.heap->length ||
      value.heap->length > IDENTITY_LIMIT) {
    return 0;
  }
  for (size_t i = 0; i < value.heap->length; i++) {
    uint16_t c = value.heap->text[i];
    if (!((c >= 'a' && c <= 'z') || (i && ((c >= '0' && c <= '9') || c == '-')))) {
      return 0;
    }
  }
  return 1;
}

static int same_text(ZxValue a, ZxValue b) {
  return a.type == ZX_STRING && b.type == ZX_STRING &&
         a.heap->length == b.heap->length &&
         !memcmp(a.heap->text, b.heap->text, a.heap->length * sizeof *a.heap->text);
}

static int taken_list(ZxValue taken) {
  if (taken.type != ZX_ARRAY || taken.heap->length > TAKEN_LIMIT) {
    return 0;
  }
  for (size_t i = 0; i < taken.heap->length; i++) {
    if (taken.heap->items[i].type != ZX_STRING) {
      return 0;
    }
  }
  return 1;
}

static void free_names(char **names, size_t count) {
  for (size_t i = 0; i < count; i++) {
    free(names[i]);
  }
  free(names);
}

/* A grant name for an error message: printable ASCII only. */
static void shown_name(ZxValue item, char *out, size_t size) {
  size_t used = 0;
  if (item.type == ZX_STRING) {
    for (size_t i = 0; i < item.heap->length && used + 1 < size; i++) {
      uint16_t c = item.heap->text[i];
      out[used++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
  }
  out[used] = 0;
}

/* The bindings an opener admits for this guest: distinct names of grants the
   host registered, at most GRANT_LIMIT, that together link no name twice
   and nothing the reviewed list already admits. Anything else stops the
   open before the image is read. */
static char **grant_names(ZxRuntime *r, ZxValue grants, size_t *count) {
  *count = 0;
  if (grants.type == ZX_VOID) {
    return NULL;
  }
  if (grants.type != ZX_ARRAY || grants.heap->length > GRANT_LIMIT) {
    zx_error("embedded guest grants must be a list of at most %u names", GRANT_LIMIT);
  }
  size_t length = grants.heap->length;
  char **names = calloc(length ? length : 1, sizeof *names);
  if (!names) {
    zx_error("out of memory");
  }
  for (size_t i = 0; i < length; i++) {
    ZxValue item = grants.heap->items[i];
    int plain = item.type == ZX_STRING && item.heap->length &&
                item.heap->length <= GRANT_NAME_LIMIT;
    for (size_t k = 0; plain && k < item.heap->length; k++) {
      plain = item.heap->text[k] != 0;
    }
    if (plain) {
      names[i] = zx_to_utf8(r, item);
    }
    const char *problem =
        !names[i] || !zx_guest_grant_known(r, names[i]) ? "unknown" : NULL;
    for (size_t j = 0; !problem && j < i; j++) {
      if (!strcmp(names[j], names[i])) {
        problem = "repeated";
      }
    }
    if (problem) {
      char shown[GRANT_NAME_LIMIT + 1];
      shown_name(item, shown, sizeof shown);
      free_names(names, i + 1);
      zx_error("%s embedded guest grant %s", problem,
               shown[0] ? shown : "(not a name)");
    }
  }
  if (!zx_guest_grants_compatible(r, names, length)) {
    free_names(names, length);
    zx_error("embedded guest grants link a name twice or one the reviewed list admits");
  }
  *count = length;
  return names;
}

/* The folder the open image file IMAGE lives in, as an open descriptor,
   checked to hold that same file; -1 when it cannot be found. */
#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
static int image_folder(int image) {
  char link[64], real[PATH_LIMIT + 1];
  snprintf(link, sizeof link, "/proc/self/fd/%d", image);
  ssize_t length = readlink(link, real, sizeof real - 1);
  if (length <= 0 || (size_t)length >= sizeof real - 1) {
    return -1;
  }
  real[length] = 0;
  char *slash = strrchr(real, '/');
  if (!slash || slash == real || !slash[1]) {
    return -1;
  }
  char base[PATH_LIMIT + 1];
  snprintf(base, sizeof base, "%s", slash + 1);
  *slash = 0;
  int folder;
  do {
    folder = open(real, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  } while (folder < 0 && errno == EINTR);
  struct stat opened, entry;
  if (folder < 0) {
    return -1;
  }
  if (fstat(image, &opened) || fstatat(folder, base, &entry, AT_SYMLINK_NOFOLLOW) ||
      opened.st_dev != entry.st_dev || opened.st_ino != entry.st_ino) {
    close(folder);
    return -1;
  }
  return folder;
}
#endif

static ZxValue identify(Embedded *app, ZxValue taken, ZxValue expected_id) {
  ZxRuntime *r = app->parent;
  ZxValue request = zx_utf8(&app->child, "{\"mode\":1}"), reply;
  if (app->command.type == ZX_VOID ||
      !call_child(app, app->command, &request, 1, &reply) || !message(reply)) {
    return zx_void();
  }
  ZxValue parsed = zx_json_parse(r, text_copy(r, reply), 1);
  ZxValue response = field(r, parsed, "value");
  ZxValue code = field(r, response, "code");
  ZxValue identity = field(r, response, "identity");
  if (!zx_truth(field(r, parsed, "ok")) || code.type != ZX_NUMBER ||
      code.number != APP_PROTOCOL || identity.type != ZX_OBJECT) {
    return zx_void();
  }
  ZxValue id = field(r, identity, "id"), name = field(r, identity, "name");
  ZxValue icon = field(r, identity, "icon");
  if (!identifier(id) || (expected_id.type != ZX_VOID && !same_text(id, expected_id)) ||
      name.type != ZX_STRING || !name.heap->length || name.heap->length > NAME_LIMIT ||
      icon.type != ZX_STRING || icon.heap->length > ICON_LIMIT) {
    return zx_void();
  }
  for (size_t i = 0; i < taken.heap->length; i++) {
    if (same_text(id, taken.heap->items[i])) {
      return zx_void();
    }
  }
  ZxValue keys[] = {zx_utf8(r, "id"), zx_utf8(r, "name"), zx_utf8(r, "icon")};
  ZxValue values[] = {text_copy(r, id), text_copy(r, name), text_copy(r, icon)};
  return zx_object(r, keys, values, 3);
}

static unsigned char *external_bytes(ZxRuntime *r, ZxValue value, size_t *length) {
  ZxValue raw = value.type == ZX_TABLE ? zx_table_get_text(r, value, "luaBytes")
                                       : field(r, value, "luaBytes");
  int lua_bytes = raw.type == ZX_STRING && raw.heap->builtin == ZX_HEAP_BYTES;
  size_t count = lua_bytes                ? raw.heap->length
                 : value.type == ZX_ARRAY ? value.heap->length
                                          : 0;
  if (count < ZX_IMAGE_HEADER_SIZE || count > IMAGE_LIMIT) {
    return NULL;
  }
  unsigned char *bytes = malloc(count);
  if (!bytes) {
    zx_error("out of memory");
  }
  if (lua_bytes) {
    for (size_t i = 0; i < count; i++) {
      bytes[i] = (unsigned char)raw.heap->text[i];
    }
  } else {
    for (size_t i = 0; i < count; i++) {
      ZxValue item = value.heap->items[i];
      if (item.type != ZX_NUMBER || !(item.number >= 0 && item.number <= 255) ||
          floor(item.number) != item.number) {
        free(bytes);
        return NULL;
      }
      bytes[i] = (unsigned char)item.number;
    }
  }
  if (!zx_image_is_current(bytes, count)) {
    free(bytes);
    return NULL;
  }
  *length = count;
  return bytes;
}

/* Reads a ZX image file. FOLDER, when given, receives the folder of the file
   that was read (image_folder), or -1. */
#ifndef __EMSCRIPTEN__
static unsigned char *file_bytes(ZxRuntime *r, ZxValue path, size_t *length,
                                 int *folder) {
  if (path.type != ZX_STRING || !path.heap->length || path.heap->length > PATH_LIMIT) {
    return NULL;
  }
  for (size_t i = 0; i < path.heap->length; i++) {
    if (!path.heap->text[i]) {
      return NULL;
    }
  }
  char *name = zx_to_utf8(r, path);
#ifdef _WIN32
  FILE *stream = zx_windows_open_regular(name);
  int fd = stream ? fileno(stream) : -1;
#else
  int fd;
  do {
    fd = open(name, O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
  } while (fd < 0 && errno == EINTR);
  FILE *stream = fd >= 0 ? fdopen(fd, "rb") : NULL;
  if (!stream && fd >= 0) {
    close(fd);
  }
#endif
  free(name);
  if (!stream) {
    return NULL;
  }
  struct stat info;
  if (fstat(fd, &info) || !S_ISREG(info.st_mode) ||
      info.st_size < ZX_IMAGE_HEADER_SIZE || (uintmax_t)info.st_size > IMAGE_LIMIT) {
    fclose(stream);
    return NULL;
  }
  size_t size = (size_t)info.st_size, used = 0;
  unsigned char *bytes = malloc(size + 1);
  if (!bytes) {
    fclose(stream);
    zx_error("out of memory");
  }
  for (;;) {
    ssize_t count = read(fd, bytes + used, size + 1 - used);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    used += (size_t)count;
    if (used > size) {
      break;
    }
  }
  if (used != size || !zx_image_is_current(bytes, size)) {
    fclose(stream);
    free(bytes);
    return NULL;
  }
  if (folder) {
#ifdef _WIN32
    *folder = zx_windows_file_directory(stream);
#else
    *folder = image_folder(fd);
#endif
  }
  fclose(stream);
  *length = size;
  return bytes;
}
#endif

static ZxValue open_app(ZxRuntime *r, void *state, ZxValue request) {
  Host *host = state;
  ZxValue image = field(r, request, "image"), broker = field(r, request, "broker");
  ZxValue taken = field(r, request, "taken"), grants = field(r, request, "grants");
  if (broker.type != ZX_FUNCTION) {
    return zx_void();
  }
  /* A separate request field prevents an older provider opening a pinned
     file as an ordinary external image and ignoring its expected identity. */
  ZxValue pinned = field(r, request, "pinnedFile");
  ZxValue expected_id = zx_void(), expected_hash = zx_void();
  if (pinned.type != ZX_VOID) {
    expected_id = field(r, pinned, "id");
    expected_hash = field(r, pinned, "sha256");
    if (image.type != ZX_VOID || grants.type != ZX_VOID ||
        field(r, request, "path").type != ZX_VOID ||
        field(r, request, "bytes").type != ZX_VOID || !identifier(expected_id) ||
        expected_hash.type != ZX_STRING || expected_hash.heap->length != 64) {
      return zx_void();
    }
  }
  if (image.type != ZX_VOID && grants.type != ZX_VOID) {
    zx_error("embedded guest grants apply only to external images");
  }
  const unsigned char *bytes;
  unsigned char *external = NULL;
  size_t length;
  uint32_t image_index = UINT32_MAX;
  char digest[65] = "";
  if (image.type != ZX_VOID) {
    ZxValue index = field(r, image, "__ziranResource");
    if (!uint32_index(index, r->program.resource_count)) {
      return zx_void();
    }
    ZxResource *data = &r->program.resources[(uint32_t)index.number];
    if (data->value.heap != image.heap ||
        strcmp(data->mime, "application/vnd.ziran.zx") || data->length > IMAGE_LIMIT ||
        !zx_image_is_current(data->bytes, data->length)) {
      return zx_void();
    }
    image_index = (uint32_t)index.number;
    bytes = data->bytes;
    length = data->length;
  }
  size_t grant_count = 0;
  char **granted = NULL;
  int folder = -1;
  if (image.type == ZX_VOID) {
    ZxValue path = field(r, pinned.type == ZX_VOID ? request : pinned, "path");
    if (pinned.type != ZX_VOID && path.type != ZX_STRING) {
      return zx_void();
    }
#ifdef __EMSCRIPTEN__
    if (path.type != ZX_VOID) {
      zx_error("openEmbeddedFile is unavailable in browsers");
    }
#endif
    if (!taken_list(taken)) {
      return zx_void();
    }
    granted = grant_names(r, grants, &grant_count);
#ifdef __EMSCRIPTEN__
    external = external_bytes(r, field(r, request, "bytes"), &length);
#else
    external = path.type == ZX_VOID
                   ? external_bytes(r, field(r, request, "bytes"), &length)
                   : file_bytes(r, path, &length, &folder);
#endif
    if (!external) {
      free_names(granted, grant_count);
      return zx_void();
    }
    bytes = external;
    zx_sha256_hex((const char *)external, length, digest);
    /* Load precisely the bytes hashed here. Do not reopen the path. */
    if (pinned.type != ZX_VOID && !equals(expected_hash, digest)) {
      free(external);
      if (folder >= 0) {
        close(folder);
      }
      return zx_void();
    }
  }
  Embedded *app = calloc(1, sizeof *app);
  if (!app) {
    free(external);
    free_names(granted, grant_count);
    if (folder >= 0) {
      close(folder);
    }
    zx_error("out of memory");
  }
  app->folder = folder;
  app->parent = r;
  app->broker = external ? zx_void() : broker;
  app->images = zx_object(r, NULL, NULL, 0);
  ZxValue kept[] = {broker, app->images};
  app->owner = zx_userdata(r, &embedded_class, app, zx_array(r, kept, 2));
  snprintf(app->prefix, sizeof app->prefix, "ziran-embedded-%u-",
           ++host->next_instance);
  Bundle *known = external ? find_bundle(host, UINT32_MAX, digest) : NULL;
  if (known) {
    snprintf(app->scope, sizeof app->scope, "%s", known->scope);
  } else if (external) {
    snprintf(app->scope, sizeof app->scope, "ziran-external-%u", ++host->next_external);
  } else {
    snprintf(app->scope, sizeof app->scope, "ziran-sheet-%u", image_index);
  }
  app->child = (ZxRuntime){.host = app,
                           .write = quiet,
                           .now = now,
                           .locale = r->locale,
                           .random_bytes = random_bytes,
                           .call_service = broker_call,
                           .explicit_services = 1,
                           .guest_parent = r,
                           .viewport = viewport,
                           .bounds = bounds,
                           .focus = focus,
                           .interpreted = 1};
  ZxRoots roots = {.parent = r->roots, .values = &app->owner, .count = 1};
  r->roots = &roots;
  int loaded = zx_protected_load(&app->child, bytes, length, NULL, 0);
  free(external);
  ZxValue result = zx_void();
  if (!loaded) {
    free_names(granted, grant_count);
    discard(app);
    r->roots = roots.parent;
    return result;
  }
  app->child.guest_folder = app->folder >= 0 ? &app->folder : NULL;
  zx_link_guest_natives(&app->child, r);
  int linked = 1;
  for (size_t i = 0; linked && i < grant_count; i++) {
    linked = zx_link_guest_grant(&app->child, r, granted[i]);
  }
  free_names(granted, grant_count);
  if (!linked) {
    discard(app);
    r->roots = roots.parent;
    return result;
  }
#ifdef ZIRAN_GUEST_PROFILE
  if (pinned.type != ZX_VOID) {
    app->guest = zx_guest_open(&app->child, digest);
    if (!app->guest) {
      discard(app);
      r->roots = roots.parent;
      return result;
    }
  }
#endif
  ZxValue init = zx_native_closure(&app->child, initialize, NULL, 0);
  ZxValue initialized, identity = zx_void();
  if (call_child(app, init, NULL, 0, &initialized)) {
    app->view = root_export(&app->child, "hostedView");
    app->command = root_export(&app->child, "hostedCommand");
    if (arity(&app->child, app->view) == 0 &&
        (app->command.type == ZX_VOID || arity(&app->child, app->command) == 1)) {
      identity =
          image.type == ZX_VOID ? identify(app, taken, expected_id) : zx_boolean(1);
    }
  }
  if (identity.type == ZX_VOID) {
    discard(app);
    r->roots = roots.parent;
    return result;
  }
  app->broker = broker;
  app->bundle = bundle(host, app, image_index, digest);
  ZxValue keys[] = {zx_utf8(r, "view"), zx_utf8(r, "command"), zx_utf8(r, "grantImage"),
                    zx_utf8(r, "close"), zx_utf8(r, "identity")};
  ZxValue values[] = {zx_native_closure(r, view, &app->owner, 1),
                      zx_native_closure(r, command, &app->owner, 1),
                      zx_native_closure(r, grant_image, &app->owner, 1),
                      zx_native_closure(r, close_app, &app->owner, 1), identity};
  result = zx_object(r, keys, values, image.type == ZX_VOID ? 5 : 4);
  r->roots = roots.parent;
  return result;
}

static void dispose_host(void *state) {
  Host *host = state;
  Bundle *entry = host->bundles;
  while (entry) {
    Bundle *next = entry->next;
    free(entry->resources);
    free(entry);
    entry = next;
  }
  free(host);
}

void zx_embedded_app_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  Host *host = calloc(1, sizeof *host);
  if (!host) {
    zx_error("out of memory");
  }
#ifdef __EMSCRIPTEN__
  (void)r;
  zx_web_register_value_service("embedded-app", open_app, host, dispose_host);
#else
  zx_register_value_service(r, "embedded-app", open_app, host, dispose_host);
#endif
}
