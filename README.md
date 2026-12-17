# Embedded apps

Compile each tool to a ZX01 image and import that image into its host as a
`*.zx.bin` resource. The suffix lets native builds include the renderers
needed by the embedded images. The guest root module exports
`hostedView(): Element` and can export
`hostedCommand(request: string): string | undefined`. The view is a JSX
fragment with no `window`. Runtime variables and UI callbacks stay with the
instance that created them. The host passes the content rectangle to `view()`
and can dispose the instance with `close()`.

A broker can call `close()` while handling a request. That immediately stops
further broker calls and image grants. The active call may unwind, but its
reply, view or callback result is discarded. Native hosts release the child
runtime after its protected call returns. Repeated closes are harmless. A
broker cannot reenter the same busy guest through its view, command or UI
callbacks. Other guest instances remain independent.

`openEmbedded(image, broker)` requires a resource from the host build. All
image entry points verify the ZX01 header and graph before initialization.
The 64 MiB image limit includes resources. The
broker receives each guest string service name and its request. Returning
`undefined` declines the call. Guests have no ambient document storage or
native providers. The host decides which APIs and which tool data a guest can
reach. Use `modules/app/protocol.ts` when the guest implements the common app
lifecycle messages.

`openEmbeddedBytes(bytes, broker, taken)` opens a compiled image that the
host read at run time, such as a file the user chose. The bytes are an array of
integers from `0` to `255`. The image passes the same
decoder checks and native allowlist as a build-time resource, and a malformed
image returns `undefined`. The guest's initializers and its identify request
run with every service call declined. The guest must export `hostedCommand`
and answer `{"mode":1}` with the `ziran/app/protocol` identity reply. Its `id`
starts with a lowercase letter, uses lowercase letters, digits and `-`, and is
at most 63 characters long. Its `name` has 1 to 128 characters, and its `icon`
has at most 4096. The open fails when `id` is in `taken`, so the host lists its
reserved IDs and the IDs of guests it has already opened. After that check,
the broker receives the guest's service calls, as it does for `openEmbedded`.
The returned app also carries that `identity`.

Lua hosts can pass `{ luaBytes = contents }` to `openEmbeddedBytes` with the
original binary string from a file or download. The C and C/Wasm hosts read
those bytes directly and apply the same size, format and identity checks.

`openEmbeddedFile(path, broker, taken)` opens the same kind of external image
from a local file on Linux and Android, such as a bundle passed on the command
line. The host reads it in C, so its bytes never enter the host heap. The path
must name a regular file, and the image then passes every
check that `openEmbeddedBytes` applies. In browsers the call throws an error
because pages have no local file paths.

For downloaded images on Linux and Android, use
`openPinnedEmbeddedFile(path, id, sha256, broker, taken)`. Obtain the expected
app ID and lowercase SHA-256 from publisher metadata authenticated by the host.
An image cannot supply its own trusted digest. The loader hashes the exact
bytes it passes to the portable decoder before running any guest code. It
checks the returned ID against `id` and the host's reserved and active IDs in
`taken` before opening the broker. A failed check returns `undefined`.
This entry accepts no additional native grants. Browsers reject file paths.
The caller remains responsible for publisher verification, private staging,
revocation and limiting the broker to authorized operations.

Pinned guests start in the portable executor. Development hosts built with
`ZIRAN_GUEST_PROFILE` count guest entries separately from host calls. When
`ZIRAN_GUEST_LLVM` is also enabled, a successful projected input callback
allows the SDK to compile hot guest functions in the background. Initialization,
identity checks, commands and drawing alone never open this gate. Only future
calls can use code published between protected calls. Closing an instance
cancels its pending work, removes its entries and keeps code alive until the
child's active and suspended frames have been discarded. Reopening creates a
fresh instance. The host still owns image replacement and saved data.

`openEmbeddedBytes` and `openEmbeddedFile` take an optional fourth argument,
`grants`. It lists up to eight distinct binding sets that the host registered
with `zx_register_guest_grant`.
Each admits its bindings for that guest only, on top of the reviewed list every
guest gets. A grant may link a name to a guest variant of the host's binding.
For example, love's `love-draw` gives a Lua guest the drawing subset of `love`.
An unknown or repeated name stops the open with an error before the image is
read, as do grants that would link one name twice or a name the reviewed list
already admits. Grants widen what a guest can call, so a host grants them only
to digest-pinned images it ships.

A guest opened from a file keeps a descriptor of the folder that file is in,
checked to hold the file that was read. Bindings that allow it, such as
`love-draw`'s image, font and sound loaders, read only beneath that folder. An
image directly in `/` gets no such folder. Browser builds using the C/Wasm
executor accept registered grants with `openEmbeddedBytes`. Their guests can
use resources inside their image and calls to the supplied broker. Browser
builds using the JavaScript executor support the reviewed bindings.

The mounted view gets an instance-specific prefix for control IDs, radio
names, labels and popover anchors. Guest code uses its original IDs when
calling `bounds` or `focus`. Use classes in tool stylesheets and `:scope` to
style the mounted root. Styles apply only inside instances of their own image.
Bundled image resources stay with their originating image and are translated
for rendering by the host.

The host can grant a dynamic `ImageHandle` or a host PNG resource to one guest
instance with `grantImage(token, image)`. Use an integer token from `0` to
`8191`. The guest uses that token in the `__ziranImage` field of an image
source. The host resolves it when projecting the view. Ungranted sources are
omitted. Pass `undefined` as the image to revoke a grant. Closing the instance
clears its grants.
