import {setAction} from "../ui/panels.js";

function download(blob, extension) {
  const link = document.createElement("a");
  link.href = URL.createObjectURL(blob);
  link.download = "valedoom-" + new Date().toISOString().replace(/[:.]/g, "-") + "." + extension;
  link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 30000);
}

export function screenCapture(screen, startAudio, status) {
  const shot = document.getElementById("screenshot");
  const record = document.getElementById("record");
  const canvas = document.createElement("canvas");
  canvas.width = screen.width * 10;
  canvas.height = screen.height * 10;
  const ctx = canvas.getContext("2d", {alpha:false});
  ctx.imageSmoothingEnabled = false;
  const supported = Boolean(window.MediaRecorder && canvas.captureStream);
  let current, feedback;

  function draw() {
    ctx.drawImage(screen, 0, 0, canvas.width, canvas.height);
  }

  shot.onclick = () => {
    draw();
    canvas.toBlob(blob => {
      if (!blob) { status.textContent = "Screenshot failed"; return; }
      download(blob, "png");
      setAction(shot, "Screenshot", "check");
      clearTimeout(feedback);
      feedback = setTimeout(() => setAction(shot, "Screenshot", "camera"), 800);
    }, "image/png");
  };

  function stop() {
    if (!current) return;
    const {recorder, stream, gain, output} = current;
    current = null;
    if (recorder?.state === "recording") recorder.stop();
    if (output) gain.disconnect(output);
    for (const track of stream.getTracks()) track.stop();
    record.setAttribute("aria-pressed", "false");
    setAction(record, "Record", "record");
  }

  record.onclick = () => {
    if (current) { stop(); return; }
    try {
      const gain = startAudio();
      const stream = canvas.captureStream(30);
      const session = current = {gain, stream};
      if (gain) {
        const output = gain.context.createMediaStreamDestination();
        gain.connect(output);
        session.output = output;
        stream.addTrack(output.stream.getAudioTracks()[0]);
      }
      const mimeType = ["video/webm;codecs=vp8,opus", "video/webm", "video/mp4"]
        .find(type => MediaRecorder.isTypeSupported(type));
      const recorder = session.recorder = new MediaRecorder(stream, {mimeType});
      const chunks = [];
      recorder.ondataavailable = ({data}) => { if (data.size) chunks.push(data); };
      recorder.onstop = () => {
        if (current === session) stop();
        if (!chunks.length) return;
        const type = recorder.mimeType || chunks[0].type;
        download(new Blob(chunks, {type}), type.startsWith("video/mp4") ? "mp4" : "webm");
      };
      recorder.onerror = () => {
        if (current === session) stop();
        status.textContent = "Recording failed";
      };
      recorder.start(1000);
      draw();
      record.setAttribute("aria-pressed", "true");
      setAction(record, "Stop recording", "stop", "Stop");
    } catch {
      stop();
      status.textContent = "Recording unavailable";
    }
  };

  return {
    frame() { if (current) draw(); },
    enable(ready) {
      if (!ready) stop();
      shot.disabled = !ready;
      record.disabled = !ready || !supported;
    },
  };
}
