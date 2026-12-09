export interface EmbeddedArea {
  x: number;
  y: number;
  width: number;
  height: number;
}

export type EmbeddedBroker = (name: string, request: string) => string | undefined;
