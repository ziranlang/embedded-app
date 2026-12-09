import type { EmbeddedArea, EmbeddedBroker } from "./contract.ts";

const imageLimit = 16 * 1024 * 1024;
const wireLimit = 1024 * 1024;

export function prepare() {
  let next = 0;
  const sheets = new Map<number, HTMLStyleElement>();
  const assetMaps = new Map<number, Map<number, number>>();

  function callValue(request, parent) {
    const index = request?.image?.__ziranResource;
    const broker: EmbeddedBroker = request?.broker;
    const data = parent.program.resources?.[index];
    if (
      !Number.isInteger(index) ||
      parent.resources[index] !== request?.image ||
      !data ||
      data.mime !== "application/vnd.ziran.zx" ||
      data.bytes.length > imageLimit ||
      typeof broker !== "function"
    ) {
      return undefined;
    }
    const child = parent.createChild(data.bytes, {
      now: parent.now,
      write: () => {},
      readData: () => {
        throw Error("embedded data requires a broker");
      },
      writeData: () => {
        throw Error("embedded data requires a broker");
      },
      callService: (name, message) => {
        if (message.length > wireLimit) {
          return undefined;
        }
        const reply = broker(name, message);
        return typeof reply === "string" && reply.length <= wireLimit
          ? reply
          : undefined;
      }
    });
    const program = child.program;
    const root = program.modules[program.root];
    const moduleId = program.strings[root.id];
    if (!root.exports.some((entry) => program.strings[entry.name] === "hostedView")) {
      return undefined;
    }
    const element = child.export(moduleId, "hostedView");
    const handle = root.exports.some(
      (entry) => program.strings[entry.name] === "hostedCommand"
    )
      ? child.export(moduleId, "hostedCommand")
      : undefined;
    if (
      typeof element !== "function" ||
      element.arity !== 0 ||
      (handle !== undefined && (typeof handle !== "function" || handle.arity !== 1))
    ) {
      return undefined;
    }
    const prefix = `ziran-embedded-${++next}-`;
    const scope = `ziran-sheet-${index}`;
    let resourceMap = assetMaps.get(index);
    if (!resourceMap) {
      resourceMap = new Map<number, number>();
      assetMaps.set(index, resourceMap);
    }
    let closed = false,
      generation = 0;
    let area: EmbeddedArea = { x: 0, y: 0, width: 0, height: 0 };
    child.viewport = () => ({ width: area.width, height: area.height });
    child.focus = (id, caret) => parent.focus?.(prefix + id, caret);
    child.bounds = (id) => {
      const box = parent.bounds?.(prefix + id);
      return box && { ...box, x: box.x - area.x, y: box.y - area.y };
    };
    if (child.styles.length && !sheets.has(index)) {
      const sheet = document.createElement("style");
      sheet.textContent = `@scope ([data-ziran-scope="${scope}"]) {\n${child.styles.join("\n")}\n}`;
      document.head.append(sheet);
      sheets.set(index, sheet);
    }

    function project(value, depth = 0, property = "") {
      if (depth > 128) {
        throw Error("embedded view is too deep");
      }
      if (typeof value === "function") {
        const stamp = generation;
        const forwarded = (...args) => {
          if (closed || generation !== stamp) {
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
          return project(value(...args), depth + 1, property);
        };
        Object.assign(forwarded, { arity: value.arity });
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
        return undefined;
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
      return Object.fromEntries(
        Object.entries(value).map(([key, field]) => [
          key,
          project(field, depth + 1, key)
        ])
      );
    }

    return {
      view(bounds: EmbeddedArea) {
        if (closed) {
          return undefined;
        }
        area = bounds;
        generation++;
        return {
          tag: "div",
          props: { "data-ziran-scope": scope },
          children: [project(element())]
        };
      },
      command(message: string) {
        if (closed || !handle || message.length > wireLimit) {
          return undefined;
        }
        const reply = handle(message);
        return typeof reply === "string" && reply.length <= wireLimit
          ? reply
          : undefined;
      },
      close() {
        closed = true;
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
