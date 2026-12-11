# Embedded app source review

Internal source review dated 2026-12-10 at `c1d4743`.

The typed entries open a build-time ZX resource, an external byte array or a
local file under a host broker. The native file entry opens the path without
blocking, requires a regular file of at most 16 MiB from fstat on the open
descriptor and reads it fully before the shared checks. The native and browser
hosts validate the image, load it with the shared decoder, link allowlisted
natives, run the initializer, check the exported view and command, identify
external guests with the broker closed, project views with prefixed IDs and
scoped styles, translate image resources and grants, and dispose guests on
close.

Local checks on Linux built a native host with the linked module and opened
build-time and external guests. External guests had service calls declined
during initialization and granted after identification. Duplicate and malformed
identities, guests without an identify reply, short, truncated, non-byte and
wrong-magic arrays, and 300 seeded byte changes were rejected or opened without
faults. The file entry opened a valid bundle and rejected a duplicate id, a
missing path, a directory, a FIFO without blocking, a 17 MiB file, a 7-byte
file, a wrong magic, a truncated bundle and an empty path. The same host ran
under AddressSanitizer and UndefinedBehaviorSanitizer without memory or
undefined-behavior errors. LeakSanitizer reported no leaks after Ziran core
34aa6e4, which stopped protected calls that raise from losing their argument
copy and native name. A hosted Icons guest whose image props are guest callbacks
rendered under AddressSanitizer without the previous heap-use-after-free in
project(), and the full Werkzeug suite passed with the linked module. The core
decoder was checked against truncated, corrupted and oversized copies of real
guest images.

## Open findings

### EMBED-2 External identities are self-declared

Medium severity. `embedded.c`, `web.ts`, `embedded.ts`.

openEmbeddedBytes accepts any well-formed identity whose id is absent from the
host's taken list. The image is not signed, and the module authenticates no
publisher. The broker is closed while the initializer and identify request run,
and afterwards receives every service call with the guest's original name.

List built-in and already open IDs in taken, and decide grants in the broker
from the host's own record of which images it built in. Do not grant built-in
services to an external guest because its id or name resembles a built-in tool.

### EMBED-6 Grants widen the natives a guest can call

Medium severity. `embedded.c`, `embedded.ts`.

Hosts can pass grants when they open an external image. Each grant is a
binding set the host registered, linked into that guest only on top of the
reviewed list, possibly as a guest variant such as love's drawing subset.
Unknown, repeated, NUL-containing or overlapping names, and names the reviewed
list already admits, stop the open before the image is read. A guest opened
from a file reads only beneath its image's folder, held as a descriptor and
checked to hold the image that was read.

Grant only to digest-pinned images the host ships or verifies before opening,
never to images a user picks or a download names, and review every new grant.

### EMBED-3 Guests share the host process and its resources

Medium severity. `embedded.c`, `web.ts`.

A guest runs in the host's thread and address space under the interpreter. The
module bounds images to 16 MiB, wire messages to 1 MiB, views to 128 levels and
image tokens to 8192, but it does not limit guest CPU time or heap growth. An
external image is passed as an array of up to 16 Mi numbers, which the host
holds in memory before validation.

Open external images only on an explicit user action, and keep privileged data
out of hosts that open untrusted images until guests can run with separate
limits.

### EMBED-4 External guests can only use natives that the host links

Low severity. `embedded.c`.

zx_link_guest_natives gives a guest only allowlisted natives that are already
registered in the host program. A native build links the natives used by its own
code and its build-time images, so a run-time image whose allowlisted natives
are absent from the host fails when it first calls them.

Hosts that accept external images should link the allowlisted natives they
support, and document that set for guest authors.

## Fixed findings

### EMBED-1 A rejected guest image could crash the host during cleanup

High severity. `embedded.c`.

The core decoder stored a function's code length before allocating its code, so
disposing a runtime whose image failed after that point read a null array. Ziran
core fb34130 stores each count only after its allocation. Both entries now load
through zx_protected_load and dispose the guest at once when the decoder,
initializer or interface checks fail.

Keep every guest load protected and dispose rejected guests before returning to
the host.

### EMBED-5 Projection could read guest values freed by a nested guest call

High severity. `embedded.c`.

callback() and view() projected a guest result that only C locals held.
Projecting an image calls its src and when props, which run guest code, and the
guest's collector could then free the outer result while project() was still
reading it. The partly built host objects and keys were also unrooted while the
guest called the host broker. Results are now kept in the guest's retained array
until the next view, and project() roots its host output and current key.

Root any guest or host value that is held across a call into either runtime.

## Scope limits

The ZX decoder, interpreter, guest native allowlist and browser runtime
createChild are core components outside this module and were reviewed only where
this module calls them.

Scoped guest stylesheets depend on the host CSS engine and browser @scope
support for isolation from the host page.

No browser run of openEmbeddedBytes was performed for this review.

[Reviewed native host](https://git.waozi.xyz/ziran/embedded-app/src/commit/c1d47430ef5a2d71c49098207efc6909cbf9c37a/embedded.c)
[Reviewed browser host](https://git.waozi.xyz/ziran/embedded-app/src/commit/c1d47430ef5a2d71c49098207efc6909cbf9c37a/web.ts)
[Reviewed typed entry](https://git.waozi.xyz/ziran/embedded-app/src/commit/c1d47430ef5a2d71c49098207efc6909cbf9c37a/embedded.ts)

The manifest follow-up at `7179e38408f1` verified the description edit.
All other manifest fields and reviewed source fingerprints matched.
