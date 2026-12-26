import { useEffect, useState } from "react";
import { applyUpdates, parseUpdate, type State, type Update } from "./stream";

export type Connection = "connecting" | "live" | "disconnected";

/** Subscribe to the stream; updates are applied once per animation frame. */
export function useStream(url: string): { state: State; connection: Connection } {
  const [state, setState] = useState<State>({});
  const [connection, setConnection] = useState<Connection>("connecting");

  useEffect(() => {
    let ws: WebSocket;
    let retry: ReturnType<typeof setTimeout> | undefined;
    let frame = 0;
    let closed = false;
    let batch: { update: Update; receivedMs: number }[] = [];

    const flush = () => {
      frame = 0;
      const b = batch;
      batch = [];
      setState((s) => applyUpdates(s, b));
    };
    const open = () => {
      setConnection("connecting");
      ws = new WebSocket(url);
      ws.onopen = () => setConnection("live");
      ws.onmessage = (e) => {
        const receivedMs = performance.timeOrigin + performance.now();
        const update = parseUpdate(String(e.data));
        if (!update) return;
        batch.push({ update, receivedMs });
        if (batch.length > 2000) batch = batch.slice(-2000); // a hidden tab gets no frames
        if (!frame) frame = requestAnimationFrame(flush);
      };
      ws.onclose = () => {
        if (closed) return;
        setConnection("disconnected");
        retry = setTimeout(open, 1000);
      };
    };
    open();
    return () => {
      closed = true;
      clearTimeout(retry);
      cancelAnimationFrame(frame);
      ws.close();
    };
  }, [url]);

  return { state, connection };
}
