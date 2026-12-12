// Same horizontal profile, seed order and time constants as the TSF strip.
// Preview never synthesizes a candidate commit or reads the trial text.
const reduced = matchMedia("(prefers-reduced-motion: reduce), (forced-colors: active)");
const play = document.querySelector<HTMLButtonElement>("#play-strip-light")!;
const status = document.getElementById("light-status")!;
let enabled = true;
let sequence = 0;

function spectrum(hex: string, dark: boolean): string[] {
  const rgb = parseInt(hex.slice(1, 7), 16);
  const r = rgb >> 16, g = (rgb >> 8) & 255, b = rgb & 255;
  const hi = Math.max(r, g, b), span = hi - Math.min(r, g, b);
  if (span < 3) return Array(5).fill(hex.slice(0, 7));
  const hue = 60 * (hi === r ? (g-b)/span : hi === g ? 2+(b-r)/span : 4+(r-g)/span);
  return [-112, -56, 0, 56, 112].map(delta => `hsl(${hue + delta} 100% ${dark ? 61 : 69}%)`);
}

export function updateLight(on: boolean): void {
  enabled = on;
  play.disabled = reduced.matches || !on;
  const message = reduced.matches ? "系统已限制动效" : on ? "随打字亮起，停下后渐隐" : "流光已关闭";
  if (status.textContent !== message) status.textContent = message;
  if (play.disabled) clearLight();
}
export function clearLight(): void {
  document.querySelectorAll(".glow-layer").forEach(layer => layer.replaceChildren());
}
reduced.addEventListener("change", () => updateLight(enabled));
document.addEventListener("visibilitychange", () => { if (document.hidden) clearLight(); });

export function lightStrip(strip: HTMLElement, x?: number): void {
  if (!enabled || reduced.matches) return;
  const layer = strip.querySelector<HTMLElement>(".glow-layer")!;
  const w = layer.clientWidth;
  if (!w) return;
  const seed = sequence++ % 4;
  const dark = strip.dataset.imeMode === "dark";
  const stock = dark ? ["#FF653C","#8B5CF6","#34D399","#38BDF8"] : ["#FF6238","#FFA07A","#FB7185","#F59E0B"];
  const color = strip.dataset.glow?.split(",")[seed] ?? stock[seed]!;
  const colors = spectrum(color, dark);
  const pulse = document.createElement("div");
  pulse.className = "glow-pulse";
  const ramp = colors.map((c,i) => c + " " + (14 + i*18) + "%");
  pulse.style.background = "linear-gradient(90deg,transparent," + ramp.join(",") + ",transparent)";
  if (layer.childElementCount >= 3) layer.firstElementChild?.remove();
  layer.appendChild(pulse);
  const origin = x ?? w / 2;
  const frames = [0,.065,.12,.2,.3,.4,.5,.65,.8,1].map(t => {
    const travel = 1 - (1-t)**3;
    const cx = origin + (seed % 2 ? -1 : 1) * w * (.3 * travel - .12);
    const radius = Math.min(w, 760) * (.23 + .44 * travel);
    return {offset:t, opacity:Math.min(t/.065,1)*(1-t)**2,
      transform:`translateX(${cx-radius}px) scaleX(${2*radius/w})`};
  });
  const animation = pulse.animate(frames, { duration:1100, fill:"both" });
  animation.onfinish = animation.oncancel = () => pulse.remove();
}
play.addEventListener("click", () => lightStrip(document.getElementById("effects-strip")!));
