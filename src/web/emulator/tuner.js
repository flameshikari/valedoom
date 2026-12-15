// Match the OpenGP5 tuner's 48 kHz input.
// Fractional endpoints keep 44.1 kHz inputs in tune too.
function resample(input, step, frame) {
  for (let i = 0; i < frame.length; i++) {
    const from = input.length - (frame.length - i) * step;
    const to = input.length - (frame.length - i - 1) * step;
    let sum = 0;
    for (let j = Math.floor(from); j < to; j++)
      sum += input[j] * (Math.min(j + 1, to) - Math.max(j, from));
    frame[i] = Math.max(-1, Math.min(1, sum / step));
  }
}

export function inputMode(game) {
  return game?.tuner_active() ? "Tuner" : ["", "Monitor", "Calibration"][game?.input_meter?.()] || "";
}

export function createMic(button, status) {
  const caption = button.querySelector("span");
  const available = Boolean(window.isSecureContext && navigator.mediaDevices?.getUserMedia && window.AudioContext);
  button.disabled = !available;
  if (!available) caption.textContent = "No mic";
  let session;

  function stop(message = "Keyboard") {
    const old = session;
    if (!old) return;
    session = null;
    old.stream?.getTracks().forEach(track => track.stop());
    old.source?.disconnect();
    old.game.preview_pitch(0);
    button.setAttribute("aria-pressed", "false");
    caption.textContent = "Mic";
    status.textContent = old.mode + " – " + message;
  }

  async function start(game, audio) {
    const mode = inputMode(game);
    if (!available || !audio || !mode || session) return;
    const request = session = {game, mode};
    caption.textContent = "Cancel";
    status.textContent = mode + " – Allow mic";
    try {
      const stream = await navigator.mediaDevices.getUserMedia({
        audio: {channelCount: 1, echoCancellation: false, noiseSuppression: false, autoGainControl: false},
        video: false,
      });
      // The user can pause, leave the mode or cancel during the permission prompt.
      if (request !== session) {
        stream.getTracks().forEach(track => track.stop());
        return;
      }
      request.stream = stream;
      if (document.hidden || inputMode(game) !== mode) { stop(); return; }
      const track = stream.getAudioTracks()[0];
      if (!track || track.readyState === "ended") { stop("No input"); return; }
      track.addEventListener("ended", () => { if (session === request) stop("Mic stopped"); }, {once:true});
      const count = 4096;
      request.step = audio.sampleRate / 48000;
      const analyser = request.analyser = audio.createAnalyser();
      analyser.fftSize = 2 ** Math.ceil(Math.log2(count * request.step));
      request.input = new Float32Array(analyser.fftSize);
      request.frame = new Float32Array(game.memory.buffer, game.tuner_input_ptr(), count);
      request.source = audio.createMediaStreamSource(stream);
      request.source.connect(analyser);
      request.next = 0;
      caption.textContent = "Mic on";
      button.setAttribute("aria-pressed", "true");
      status.textContent = mode + " – Listening";
    } catch (error) {
      if (session === request) stop(error.name === "NotAllowedError" ? "Mic denied" : "No input");
    }
  }

  function listen(now) {
    if (!session) return;
    if (session.mode !== inputMode(session.game)) { stop(); return; }
    if (!session.analyser || now < session.next) return;
    const {analyser, input, step, frame, game} = session;
    analyser.getFloatTimeDomainData(input);
    resample(input, step, frame);
    game.tuner_listen();
    // Keep the cadence on 120/144 Hz displays without replaying missed frames.
    session.next = Math.max(now, session.next + 20);
  }
  return {start, stop, listen, get active() { return Boolean(session); }};
}
