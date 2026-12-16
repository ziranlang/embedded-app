type ImageHandle = { __ziranImage: number; mime: string };
type Resource = { __ziranResource: number; mime: string };
import type { EmbeddedArea, EmbeddedBroker } from "./contract.ts";

const imageHeaderSize = 16;
const imageLimit = 64 * 1024 * 1024;
const wireLimit = 1024 * 1024;
const imageTokens = 8192;
const identityLimit = 63;
const nameLimit = 128;
const iconLimit = 4096;
const takenLimit = 256;
const appProtocol = 0x41505031;

function validToken(token: number): boolean {
  return Number.isInteger(token) && token >= 0 && token < imageTokens;
}

function externalBytes(source: unknown): Uint8Array | undefined {
  if (
    !Array.isArray(source) ||
    source.length < imageHeaderSize ||
    source.length > imageLimit
  ) {
    return undefined;
  }
  const bytes = new Uint8Array(source.length);
  for (let index = 0; index < source.length; index++) {
    const byte = source[index];
    if (!Number.isInteger(byte) || byte < 0 || byte > 255) {
      return undefined;
    }
    bytes[index] = byte;
  }
  return bytes;
}

function identifier(id: unknown): boolean {
  return (
    typeof id === "string" && id.length <= identityLimit && /^[a-z][a-z0-9-]*$/.test(id)
  );
}

function identify(handle, taken: string[]) {
  let response;
  try {
    const reply = handle('{"mode":1}');
    if (typeof reply !== "string" || reply.length > wireLimit) {
      return undefined;
    }
    response = JSON.parse(reply);
  } catch {
    return undefined;
  }
  const identity = response?.identity;
  if (
    response?.code !== appProtocol ||
    !identity ||
    typeof identity !== "object" ||
    !identifier(identity.id) ||
    typeof identity.name !== "string" ||
    !identity.name.length ||
    identity.name.length > nameLimit ||
    typeof identity.icon !== "string" ||
    identity.icon.length > iconLimit ||
    taken.includes(identity.id)
  ) {
    return undefined;
  }
  return { id: identity.id, name: identity.name, icon: identity.icon };
}

export function prepare() {
  let next = 0,
    nextExternal = 0;
  const sheets = new Map<string, HTMLStyleElement>();
  const assetMaps = new Map<string, Map<number, number>>();
  const externals: { bytes: Uint8Array; scope: string }[] = [];

  function externalScope(bytes: Uint8Array): string {
    const known = externals.find(
      (entry) =>
        entry.bytes.length === bytes.length &&
        entry.bytes.every((byte, at) => byte === bytes[at])
    );
    if (known) {
      return known.scope;
    }
    const scope = `ziran-external-${++nextExternal}`;
    externals.push({ bytes, scope });
    return scope;
  }

  function callValue(request, parent) {
    const broker: EmbeddedBroker = request?.broker;
    if (typeof broker !== "function") {
      return undefined;
    }
    if (request?.path !== undefined || request?.pinnedFile !== undefined) {
      throw Error("openEmbeddedFile is unavailable in browsers");
    }
    if (request?.grants !== undefined) {
      throw Error("embedded guest grants are unavailable in browsers");
    }
    let bytes: Uint8Array, scope: string | undefined;
    let taken: string[] | undefined;
    if (request?.image !== undefined) {
      const index = request.image.__ziranResource;
      const data = parent.program.resources?.[index];
      if (
        !Number.isInteger(index) ||
        parent.resources[index] !== request.image ||
        !data ||
        data.mime !== "application/vnd.ziran.zx" ||
        data.bytes.length < imageHeaderSize ||
        data.bytes.length > imageLimit
      ) {
        return undefined;
      }
      bytes = data.bytes;
      scope = `ziran-sheet-${index}`;
    } else {
      const external = externalBytes(request?.bytes);
      taken = request?.taken;
      if (
        !external ||
        !Array.isArray(taken) ||
        taken.length > takenLimit ||
        !taken.every((id) => typeof id === "string")
      ) {
        return undefined;
      }
      bytes = external;
    }
    let granted = taken === undefined;
    let child;
    try {
      // The shared decoder checks the ZX03 header and graph for both inputs.
      child = parent.createChild(bytes, {
        now: parent.now,
        write: () => {},
        readData: () => {
          throw Error("embedded data requires a broker");
        },
        writeData: () => {
          throw Error("embedded data requires a broker");
        },
        callService: (name, message) => {
          if (!granted || message.length > wireLimit) {
            return undefined;
          }
          const reply = broker(name, message);
          return granted && typeof reply === "string" && reply.length <= wireLimit
            ? reply
            : undefined;
        }
      });
    } catch {
      return undefined;
    }
    const program = child.program;
    const root = program.modules[program.root];
    const moduleId = program.strings[root.id];
    if (!root.exports.some((entry) => program.strings[entry.name] === "hostedView")) {
      return undefined;
    }
    scope ??= externalScope(bytes);
    const prefix = `ziran-embedded-${++next}-`;
    let resourceMap = assetMaps.get(scope);
    if (!resourceMap) {
      resourceMap = new Map<number, number>();
      assetMaps.set(scope, resourceMap);
    }
    const images = new Map<number, ImageHandle | Resource>();
    let closed = false,
      busy = false,
      generation = 0;

    // Block broker reentry until the active guest call returns. Projection
    // may then evaluate additional guest callbacks for image properties.
    function invoke(fn, args) {
      busy = true;
      try {
        const result = fn(...args);
        return closed ? undefined : result;
      } finally {
        busy = false;
      }
    }

    let area: EmbeddedArea = { x: 0, y: 0, width: 0, height: 0 };
    child.viewport = () => ({ width: area.width, height: area.height });
    child.focus = (id, caret) => {
      if (!closed) {
        parent.focus?.(prefix + id, caret);
      }
    };
    child.bounds = (id) => {
      if (closed) {
        return undefined;
      }
      const box = parent.bounds?.(prefix + id);
      return box && { ...box, x: box.x - area.x, y: box.y - area.y };
    };
    child.native = (name) => {
      if (!parent.guestNative) {
        throw Error("embedded native runtime is unavailable");
      }
      return parent.guestNative(name, child);
    };
    let element, handle;
    try {
      element = child.export(moduleId, "hostedView");
      handle = root.exports.some(
        (entry) => program.strings[entry.name] === "hostedCommand"
      )
        ? child.export(moduleId, "hostedCommand")
        : undefined;
    } catch {
      return undefined;
    }
    if (
      typeof element !== "function" ||
      element.length !== 0 ||
      (handle !== undefined && (typeof handle !== "function" || handle.length !== 1))
    ) {
      return undefined;
    }
    const identity = taken === undefined ? undefined : identify(handle, taken);
    if (taken !== undefined && (!handle || !identity)) {
      return undefined;
    }
    granted = true;
    if (child.styles.length && !sheets.has(scope)) {
      const sheet = document.createElement("style");
      sheet.textContent = `@scope ([data-ziran-scope="${scope}"]) {\n${child.styles.join("\n")}\n}`;
      document.head.append(sheet);
      sheets.set(scope, sheet);
    }

    function project(value, depth = 0, property = "") {
      if (closed) {
        return undefined;
      }
      if (depth > 128) {
        throw Error("embedded view is too deep");
      }
      if (typeof value === "function") {
        const stamp = generation;
        const forwarded = (...args) => {
          if (closed || busy || generation !== stamp) {
            return undefined;
          }
          if (args.length && args[0] && typeof args[0] === "object") {
            const event = { ...args[0] };
            if (typeof event.clientX === "number") {
              event.clientX -= area.x;
            }
            if (typeof event.clientY === "number") {
              event.clientY -= area.y;
            }
            args[0] = event;
          }
          const result = project(invoke(value, args), depth + 1, property);
          return closed ? undefined : result;
        };
        Object.defineProperty(forwarded, "length", { value: value.length });
        return forwarded;
      }
      if (
        typeof value === "string" &&
        value &&
        ["id", "htmlFor", "popoverAnchor", "name"].includes(property)
      ) {
        return prefix + value;
      }
      if (!value || typeof value !== "object") {
        return value;
      }
      if (Array.isArray(value)) {
        return value.map((child) => project(child, depth + 1));
      }
      if ("__ziranImage" in value) {
        const token = value.__ziranImage;
        return property === "src" && validToken(token) ? images.get(token) : undefined;
      }
      if ("__ziranResource" in value) {
        const source = value.__ziranResource;
        const resource = program.resources?.[source];
        if (
          !resource ||
          child.resources[source] !== value ||
          !resource.mime.startsWith("image/")
        ) {
          return undefined;
        }
        const resources = (parent.program.resources ??= []);
        if (!resourceMap.has(source)) {
          resourceMap.set(source, resources.push(resource) - 1);
        }
        return { __ziranResource: resourceMap.get(source), mime: resource.mime };
      }
      if (value.tag === "window") {
        throw Error("embedded views must render a fragment");
      }
      const projected = Object.fromEntries(
        Object.entries(value).map(([key, field]) => [
          key,
          project(field, depth + 1, key)
        ])
      );
      if (projected.tag === "img") {
        const props = projected.props;
        const when = typeof props?.when === "function" ? props.when() : props?.when;
        if (props?.when !== undefined && !when) {
          return undefined;
        }
        const src = typeof props?.src === "function" ? props.src() : props?.src;
        if (src === undefined) {
          return undefined;
        }
        props.when = when;
        props.src = src;
      }
      return projected;
    }

    return {
      ...(identity && { identity }),
      view(bounds: EmbeddedArea) {
        if (closed || busy) {
          return undefined;
        }
        area = bounds;
        generation++;
        const content = project(invoke(element, []));
        if (closed) {
          return undefined;
        }
        return {
          tag: "div",
          props: { "data-ziran-scope": scope },
          children: [content]
        };
      },
      command(message: string) {
        if (closed || busy || !handle || message.length > wireLimit) {
          return undefined;
        }
        const reply = invoke(handle, [message]);
        return typeof reply === "string" && reply.length <= wireLimit
          ? reply
          : undefined;
      },
      grantImage(token: number, image: ImageHandle | Resource | undefined) {
        if (closed || !validToken(token)) {
          return false;
        }
        if (image === undefined) {
          images.delete(token);
        } else if (image === null || typeof image !== "object") {
          return false;
        } else if ("__ziranResource" in image) {
          const index = image.__ziranResource;
          const resource: Resource | undefined = parent.resources[index];
          if (
            !Number.isInteger(index) ||
            index < 0 ||
            parent.program.resources?.[index]?.mime !== "image/png" ||
            resource?.__ziranResource !== index
          ) {
            return false;
          }
          images.set(token, resource);
        } else if (
          !Number.isInteger(image?.__ziranImage) ||
          image.__ziranImage <= 0 ||
          image.__ziranImage > 2147483647
        ) {
          return false;
        } else {
          images.set(token, image);
        }
        return true;
      },
      close() {
        closed = true;
        granted = false;
        images.clear();
      }
    };
  }

  return {
    callValue,
    dispose: () => {
      for (const sheet of sheets.values()) {
        sheet.remove();
      }
    }
  };
}
