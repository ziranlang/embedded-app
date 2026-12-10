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
