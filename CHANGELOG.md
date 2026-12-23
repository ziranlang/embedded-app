# Changelog

## [Unreleased]

- Text typed into Material UI fields reaches an embedded app.
- Read and write service JSON with the raw `ziran/json` host codec instead of
  the runner's JavaScript `JSON`. Malformed requests fail as before; a reply
  value with no JSON form is now a named error rather than silently omitted.

- Copy message text as explicit UTF-16 between runtimes and read byte envelopes
  as ordinary objects, removing dependencies on deleted runtime Lua helpers.
- Pin `host 48b66f11`.
