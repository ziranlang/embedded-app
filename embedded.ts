import type { Element, ImageHandle, Resource } from "ziran";
import { valueService } from "ziran";

import type { EmbeddedArea, EmbeddedBroker } from "./contract";

export type { EmbeddedArea, EmbeddedBroker } from "./contract";

export interface EmbeddedApp {
  view: (area: EmbeddedArea) => Element | undefined;
  command: (request: string) => string | undefined;
  grantImage: (token: number, image: ImageHandle | Resource | undefined) => boolean;
  close: () => void;
}

export interface EmbeddedIdentity {
  id: string;
  name: string;
  icon: string;
}

export interface ExternalApp extends EmbeddedApp {
  identity: EmbeddedIdentity;
}

export interface LuaImageBytes {
  luaBytes: string;
}

const host = valueService("embedded-app");

export function openEmbedded(
  image: Resource,
  broker: EmbeddedBroker
): EmbeddedApp | undefined {
  const app = host({ image, broker });
  if (app === undefined) {
    return undefined;
  }
  return app as EmbeddedApp;
}

export function openEmbeddedBytes(
  bytes: number[] | LuaImageBytes,
  broker: EmbeddedBroker,
  taken: string[],
  grants?: string[]
): ExternalApp | undefined {
  const app =
    grants === undefined
      ? host({ bytes, broker, taken })
      : host({ bytes, broker, taken, grants });
  if (app === undefined) {
    return undefined;
  }
  return app as ExternalApp;
}

export function openEmbeddedFile(
  path: string,
  broker: EmbeddedBroker,
  taken: string[],
  grants?: string[]
): ExternalApp | undefined {
  const app =
    grants === undefined
      ? host({ path, broker, taken })
      : host({ path, broker, taken, grants });
  if (app === undefined) {
    return undefined;
  }
  return app as ExternalApp;
}

// The host obtains id and sha256 from authenticated publisher metadata.
export function openPinnedEmbeddedFile(
  path: string,
  id: string,
  sha256: string,
  broker: EmbeddedBroker,
  taken: string[]
): ExternalApp | undefined {
  const app = host({ pinnedFile: { path, id, sha256 }, broker, taken });
  if (app === undefined) {
    return undefined;
  }
  return app as ExternalApp;
}
