/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — La Cabina: estudio virtual dominicano de JARVIS (Three.js, todo procedural y original).
// Se dibuja dentro de la fuente de navegador de OBS (proceso aparte, acelerado por GPU). El estado real
// (quién habla y con qué nivel de voz, cámara, pantalla, programa) llega del JARVIS Core ~30 veces por segundo.
import * as THREE from 'three';

const Q = new URLSearchParams(location.search);
const QUALITY = Q.get('q') || 'high'; // low | medium | high
const PREVIEW = Q.has('preview');      // vista previa en el panel (más ligera)
const DEMO = Q.get('demo');            // solo para revisar el dibujo: nombre del agente que «habla»
const TAU = Math.PI * 2;
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
const lerp = (a, b, t) => a + (b - a) * t;
const damp = (cur, tgt, rate, dt) => cur + (tgt - cur) * (1 - Math.exp(-rate * dt));

// ------------------------------------------------------------------ renderizador
const renderer = new THREE.WebGLRenderer({ antialias: QUALITY !== 'low', powerPreference: 'high-performance' });
renderer.setPixelRatio(QUALITY === 'high' && !PREVIEW ? Math.min(devicePixelRatio, 1.5) : 1);
renderer.setSize(innerWidth, innerHeight);
renderer.outputColorSpace = THREE.SRGBColorSpace;
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.05;
renderer.shadowMap.enabled = QUALITY !== 'low';
renderer.shadowMap.type = THREE.PCFShadowMap;
document.body.appendChild(renderer.domElement);

const scene = new THREE.Scene();
scene.background = new THREE.Color(0x07080c);
scene.fog = new THREE.Fog(0x07080c, 14, 30);
const camera = new THREE.PerspectiveCamera(38, innerWidth / innerHeight, 0.05, 80);
addEventListener('resize', () => { renderer.setSize(innerWidth, innerHeight); camera.aspect = innerWidth / innerHeight; camera.updateProjectionMatrix(); });

// ------------------------------------------------------------------ texturas procedurales
function canvasTex(w, h, draw, repeat) {
  const c = document.createElement('canvas'); c.width = w; c.height = h;
  const g = c.getContext('2d'); draw(g, w, h);
  const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace; t.anisotropy = 4;
  if (repeat) { t.wrapS = t.wrapT = THREE.RepeatWrapping; t.repeat.set(repeat[0], repeat[1]); }
  t.userData = { c, g };
  return t;
}
const brickTex = canvasTex(512, 512, (g, w, h) => {
  g.fillStyle = '#2a1714'; g.fillRect(0, 0, w, h);
  const bh = 32, bw = 96;
  for (let y = 0; y < h; y += bh) for (let x = -((y / bh) % 2) * bw / 2; x < w; x += bw) {
    const v = 60 + Math.random() * 40;
    g.fillStyle = `rgb(${v + 40},${v * 0.45},${v * 0.35})`;
    g.fillRect(x + 2, y + 2, bw - 4, bh - 4);
  }
}, [4, 2]);
const floorTex = canvasTex(512, 512, (g, w, h) => {
  g.fillStyle = '#16120f'; g.fillRect(0, 0, w, h);
  for (let x = 0; x < w; x += 64) { g.fillStyle = `rgba(255,220,180,${0.02 + Math.random() * 0.03})`; g.fillRect(x, 0, 62, h); }
  for (let i = 0; i < 900; i++) { g.fillStyle = `rgba(0,0,0,${Math.random() * 0.12})`; g.fillRect(Math.random() * w, Math.random() * h, 40 * Math.random(), 1); }
}, [6, 6]);
// arte urbano propio (no copia de ningún programa): trazos de spray con los colores de la bandera
const graffitiTex = canvasTex(1024, 512, (g, w, h) => {
  g.fillStyle = '#121218'; g.fillRect(0, 0, w, h);
  const cols = ['#002d62', '#ce1126', '#ffffff', '#ffb02e', '#3ad1ff'];
  for (let i = 0; i < 70; i++) {
    g.strokeStyle = cols[i % cols.length]; g.globalAlpha = 0.25 + Math.random() * 0.5; g.lineWidth = 6 + Math.random() * 26; g.lineCap = 'round';
    g.beginPath(); const x = Math.random() * w, y = Math.random() * h; g.moveTo(x, y);
    g.bezierCurveTo(x + (Math.random() - .5) * 400, y + (Math.random() - .5) * 300, x + (Math.random() - .5) * 400, y + (Math.random() - .5) * 300, x + (Math.random() - .5) * 500, y + (Math.random() - .5) * 200);
    g.stroke();
  }
  g.globalAlpha = 1; g.font = '900 150px Impact, Arial Black, sans-serif'; g.textAlign = 'center';
  g.lineWidth = 14; g.strokeStyle = '#000'; g.strokeText('QUISQUEYA', w / 2, h / 2 + 50);
  const gr = g.createLinearGradient(0, h / 2 - 80, 0, h / 2 + 60); gr.addColorStop(0, '#3ad1ff'); gr.addColorStop(0.5, '#ffffff'); gr.addColorStop(1, '#ff3d57');
  g.fillStyle = gr; g.fillText('QUISQUEYA', w / 2, h / 2 + 50);
  g.font = 'italic 700 46px Segoe UI, sans-serif'; g.fillStyle = '#ffb02e'; g.fillText('cultura · calle · conversación', w / 2, h / 2 + 120);
});

// ------------------------------------------------------------------ materiales
const M = (o) => new THREE.MeshStandardMaterial(o);
const matFloor = M({ map: floorTex, roughness: 0.38, metalness: 0.15 });
const matBrick = M({ map: brickTex, roughness: 0.92 });
const matDark = M({ color: 0x15161c, roughness: 0.6, metalness: 0.3 });
const matMetal = M({ color: 0x2b2f3a, roughness: 0.3, metalness: 0.85 });
const matBlack = M({ color: 0x0b0b0e, roughness: 0.5, metalness: 0.4 });
const matDesk = M({ color: 0x1b1d26, roughness: 0.22, metalness: 0.55 });
const matWood = M({ color: 0x6b4428, roughness: 0.55 });
const glow = (c, i = 2.5) => new THREE.MeshStandardMaterial({ color: 0x000000, emissive: new THREE.Color(c), emissiveIntensity: i, roughness: 1 });

// ------------------------------------------------------------------ escenario
const studio = new THREE.Group(); scene.add(studio);
const floor = new THREE.Mesh(new THREE.PlaneGeometry(30, 30), matFloor); floor.rotation.x = -Math.PI / 2; floor.receiveShadow = true; studio.add(floor);
const back = new THREE.Mesh(new THREE.PlaneGeometry(22, 8), matBrick); back.position.set(0, 4, -6.5); back.receiveShadow = true; studio.add(back);
for (const s of [-1, 1]) { const w = new THREE.Mesh(new THREE.PlaneGeometry(14, 8), matBrick); w.position.set(s * 9, 4, -0.5); w.rotation.y = -s * Math.PI / 2; studio.add(w); }
// tarima
const stage = new THREE.Mesh(new THREE.CylinderGeometry(3.4, 3.55, 0.16, 64), matDark);
stage.position.set(0, 0.08, -1.9); stage.receiveShadow = true; studio.add(stage);
const stageRim = new THREE.Mesh(new THREE.TorusGeometry(3.55, 0.022, 6, 96), glow(0x0a5cff, 3)); stageRim.rotation.x = Math.PI / 2; stageRim.position.set(0, 0.165, -1.9); studio.add(stageRim);

// pantalla LED gigante (contenido dibujado en vivo)
const ledTex = canvasTex(1536, 640, () => {});
const led = new THREE.Mesh(new THREE.PlaneGeometry(9.6, 4), new THREE.MeshBasicMaterial({ map: ledTex, toneMapped: false }));
led.position.set(0, 3.55, -6.35); studio.add(led);
const ledFrame = new THREE.Mesh(new THREE.BoxGeometry(9.9, 4.3, 0.18), matBlack); ledFrame.position.set(0, 3.55, -6.47); studio.add(ledFrame);
// pantallas laterales (noticias / quién habla)
function sideScreen(x, ry) {
  const t = canvasTex(768, 432, () => {});
  const m = new THREE.Mesh(new THREE.PlaneGeometry(3.2, 1.8), new THREE.MeshBasicMaterial({ map: t, toneMapped: false }));
  m.position.set(x, 2.9, -4.6); m.rotation.y = ry; studio.add(m);
  const f = new THREE.Mesh(new THREE.BoxGeometry(3.35, 1.95, 0.12), matBlack); f.position.copy(m.position); f.rotation.y = ry; f.translateZ(-0.08); studio.add(f);
  const pole = new THREE.Mesh(new THREE.CylinderGeometry(0.05, 0.05, 2.0), matMetal); pole.position.set(x, 1.0, -4.7); studio.add(pole);
  return t;
}
const newsTex = sideScreen(-6.1, 0.55), whoTex = sideScreen(6.1, -0.55);
// panel de arte urbano y letrero de neón propio
const graffiti = new THREE.Mesh(new THREE.PlaneGeometry(6, 3), M({ map: graffitiTex, roughness: 0.9 })); graffiti.position.set(-8.95, 3.1, -1.5); graffiti.rotation.y = Math.PI / 2; studio.add(graffiti);
const neonTex = canvasTex(1024, 256, (g, w, h) => {
  g.clearRect(0, 0, w, h); g.font = '800 130px Segoe UI, sans-serif'; g.textAlign = 'center'; g.textBaseline = 'middle';
  g.shadowColor = '#ff2d55'; g.shadowBlur = 40; g.fillStyle = '#ff6b85'; g.fillText('LA CABINA', w / 2, h / 2 - 10);
  g.shadowColor = '#3ad1ff'; g.shadowBlur = 25; g.font = '600 46px Segoe UI'; g.fillStyle = '#9feaff'; g.fillText('· JARVIS STUDIO ·', w / 2, h / 2 + 85);
});
const neon = new THREE.Mesh(new THREE.PlaneGeometry(4.8, 1.2), new THREE.MeshBasicMaterial({ map: neonTex, transparent: true, toneMapped: false }));
neon.position.set(8.95, 4.2, -1.8); neon.rotation.y = -Math.PI / 2; studio.add(neon);
// tiras de luz con los colores de la bandera
for (const [z, c] of [[-6.3, 0x0047ff], [-6.25, 0xe0233a]]) { const s = new THREE.Mesh(new THREE.BoxGeometry(22, 0.04, 0.04), glow(c, 2.2)); s.position.set(0, z === -6.3 ? 0.06 : 7.6, z); studio.add(s); }
for (const sx of [-1, 1]) { const v = new THREE.Mesh(new THREE.BoxGeometry(0.06, 7.4, 0.06), glow(sx < 0 ? 0x0047ff : 0xe0233a, 2)); v.position.set(sx * 5.2, 3.7, -6.3); studio.add(v); }
// palmas en macetas (originales)
function palm(x, z) {
  const g = new THREE.Group(); g.position.set(x, 0, z);
  const pot = new THREE.Mesh(new THREE.CylinderGeometry(0.35, 0.28, 0.6, 20), M({ color: 0x23242c, roughness: 0.4, metalness: 0.3 })); pot.position.y = 0.3; g.add(pot);
  const trunk = new THREE.Mesh(new THREE.CylinderGeometry(0.05, 0.08, 1.8, 8), matWood); trunk.position.y = 1.4; trunk.rotation.z = 0.08; g.add(trunk);
  const leafM = new THREE.MeshStandardMaterial({ color: 0x2f6b34, roughness: 0.7, side: THREE.DoubleSide });
  for (let i = 0; i < 9; i++) {
    const leaf = new THREE.Mesh(new THREE.PlaneGeometry(0.28, 1.25, 1, 4), leafM);
    const p = leaf.geometry.attributes.position; for (let k = 0; k < p.count; k++) { const y = p.getY(k); p.setZ(k, -0.25 * (y + 0.6) ** 2); }
    leaf.geometry.computeVertexNormals();
    leaf.position.set(0, 2.3, 0); leaf.rotation.set(-0.9, (i / 9) * TAU, 0, 'YXZ'); leaf.translateY(0.55); g.add(leaf);
  }
  studio.add(g);
}
palm(-7.4, -4.8); palm(7.4, -4.8);
// estructura de luces (truss) y focos
const truss = new THREE.Group(); studio.add(truss);
for (const z of [-3.5, 1.5]) { const b = new THREE.Mesh(new THREE.BoxGeometry(14, 0.22, 0.22), matMetal); b.position.set(0, 6.6, z); truss.add(b); }
const spotCones = [];
for (let i = 0; i < 6; i++) {
  const x = -5 + i * 2;
  const can = new THREE.Mesh(new THREE.CylinderGeometry(0.16, 0.22, 0.42, 14), matBlack); can.position.set(x, 6.3, -3.5); can.rotation.x = 0.5; truss.add(can);
  const cone = new THREE.Mesh(new THREE.ConeGeometry(1.4, 6, 24, 1, true), new THREE.MeshBasicMaterial({ color: i % 2 ? 0x3a7bff : 0xff4d6d, transparent: true, opacity: 0.05, depthWrite: false, blending: THREE.AdditiveBlending, side: THREE.DoubleSide }));
  cone.position.set(x, 3.4, -2.4); cone.rotation.x = 0.35; studio.add(cone); spotCones.push(cone);
}

// ------------------------------------------------------------------ luces
scene.add(new THREE.HemisphereLight(0x8fa6ff, 0x20140f, 0.35));
const key = new THREE.SpotLight(0xfff1e0, 260, 30, 0.6, 0.55, 1.6); key.position.set(2.5, 7, 6); key.target.position.set(0, 1, -1.6);
key.castShadow = renderer.shadowMap.enabled; key.shadow.mapSize.set(QUALITY === 'high' ? 2048 : 1024, QUALITY === 'high' ? 2048 : 1024); key.shadow.bias = -0.0004;
scene.add(key, key.target);
const fill = new THREE.SpotLight(0x9ab8ff, 120, 30, 0.7, 0.8, 1.6); fill.position.set(-5, 6, 4); fill.target.position.set(0, 1, -1.6); scene.add(fill, fill.target);
const rimBlue = new THREE.PointLight(0x2f6bff, 40, 14, 1.8); rimBlue.position.set(-5, 3, -5); scene.add(rimBlue);
const rimRed = new THREE.PointLight(0xff2d55, 40, 14, 1.8); rimRed.position.set(5, 3, -5); scene.add(rimRed);

// ------------------------------------------------------------------ mesa curva frente a la cámara
// Los presentadores se sientan en un arco cóncavo hacia la cámara (centro de curvatura C, delante de ellos);
// la mesa va entre ellos y la cámara.
const C = new THREE.Vector3(0, 0, 3.0), RH = 4.55, RD_IN = 3.78, RD_OUT = 4.2, ARC = 0.62;
const arcPt = (a, r, y = 0) => new THREE.Vector3(C.x + Math.sin(a) * r, y, C.z - Math.cos(a) * r);
const faceC = (p) => Math.atan2(C.x - p.x, C.z - p.z);
const deskTop = new THREE.Mesh(new THREE.RingGeometry(RD_IN - 0.02, RD_OUT, 64, 1, Math.PI / 2 - ARC, ARC * 2), matDesk);
deskTop.rotation.x = -Math.PI / 2; deskTop.position.set(C.x, 0.95, C.z); deskTop.receiveShadow = true; studio.add(deskTop);
const deskEdge = new THREE.Mesh(new THREE.CylinderGeometry(RD_IN, RD_IN, 0.06, 64, 1, true, Math.PI - ARC, ARC * 2), matDesk); deskEdge.position.set(C.x, 0.92, C.z); studio.add(deskEdge);
const deskFront = new THREE.Mesh(new THREE.CylinderGeometry(RD_IN, RD_IN, 0.8, 64, 1, true, Math.PI - ARC, ARC * 2), new THREE.MeshStandardMaterial({ color: 0x14151c, roughness: 0.45, metalness: 0.4, side: THREE.DoubleSide }));
deskFront.position.set(C.x, 0.5, C.z); deskFront.castShadow = true; studio.add(deskFront);
const deskStrip = new THREE.Mesh(new THREE.CylinderGeometry(RD_IN - 0.01, RD_IN - 0.01, 0.035, 64, 1, true, Math.PI - ARC, ARC * 2), glow(0x3a7bff, 3)); deskStrip.material.side = THREE.DoubleSide;
deskStrip.position.set(C.x, 0.83, C.z); studio.add(deskStrip);
const deskStrip2 = new THREE.Mesh(new THREE.CylinderGeometry(RD_IN - 0.01, RD_IN - 0.01, 0.02, 64, 1, true, Math.PI - ARC, ARC * 2), glow(0xe0233a, 2.4)); deskStrip2.material.side = THREE.DoubleSide;
deskStrip2.position.set(C.x, 0.16, C.z); studio.add(deskStrip2);
const deskLogoTex = canvasTex(1024, 160, (g, w, h) => { g.clearRect(0, 0, w, h); g.font = '800 92px Segoe UI'; g.textAlign = 'center'; g.fillStyle = '#ffffff'; g.shadowColor = '#3ad1ff'; g.shadowBlur = 20; g.fillText('LA CABINA', w / 2, 112); });
const deskLogo = new THREE.Mesh(new THREE.PlaneGeometry(1.5, 0.235), new THREE.MeshBasicMaterial({ map: deskLogoTex, transparent: true, toneMapped: false }));
{ const p = arcPt(0, RD_IN - 0.015, 0.5); deskLogo.position.copy(p); deskLogo.rotation.y = faceC(p); studio.add(deskLogo); }

const SEAT_ANG = [-0.4, -0.13, 0.14, 0.41];
function seatPos(i) { return arcPt(SEAT_ANG[i], RH); }
function chair(p, a) {
  const g = new THREE.Group(); g.position.copy(p); g.rotation.y = a; g.translateZ(-0.12);
  const seat = new THREE.Mesh(new THREE.BoxGeometry(0.55, 0.1, 0.55), M({ color: 0x1d1f27, roughness: 0.55 })); seat.position.y = 0.55; seat.castShadow = true; g.add(seat);
  const backr = new THREE.Mesh(new THREE.BoxGeometry(0.55, 0.75, 0.08), M({ color: 0x1d1f27, roughness: 0.55 })); backr.position.set(0, 0.98, -0.27); backr.castShadow = true; g.add(backr);
  const pole = new THREE.Mesh(new THREE.CylinderGeometry(0.04, 0.04, 0.45), matMetal); pole.position.y = 0.3; g.add(pole);
  for (let k = 0; k < 5; k++) { const leg = new THREE.Mesh(new THREE.BoxGeometry(0.04, 0.03, 0.34), matMetal); leg.position.y = 0.08; leg.rotation.y = (k / 5) * TAU; leg.translateZ(0.17); g.add(leg); }
  studio.add(g);
}
// micrófono de brazo articulado: sale de la mesa por un lado y queda junto a la boca, sin tapar la cara
function micArm(p, a, side = 1) {
  const g = new THREE.Group(); g.position.set(p.x, 0.98, p.z); g.rotation.y = a; studio.add(g);
  const base = new THREE.Group(); base.position.set(side * 0.34, 0, 0.6); g.add(base);
  base.add(new THREE.Mesh(new THREE.BoxGeometry(0.07, 0.1, 0.07), matBlack));
  const up = new THREE.Mesh(new THREE.CylinderGeometry(0.013, 0.013, 0.42), matMetal); up.position.set(0, 0.22, -0.02); up.rotation.x = -0.15; base.add(up);
  const fore = new THREE.Mesh(new THREE.CylinderGeometry(0.011, 0.011, 0.3), matMetal); fore.position.set(-side * 0.08, 0.43, -0.12); fore.rotation.set(0.9, 0, side * 0.7); base.add(fore);
  const mic = new THREE.Mesh(new THREE.CapsuleGeometry(0.04, 0.12, 6, 14), M({ color: 0x111216, roughness: 0.35, metalness: 0.7 }));
  mic.position.set(-side * 0.17, 0.45, -0.2); mic.rotation.set(1.25, 0, side * 0.5); base.add(mic);
  const foam = new THREE.Mesh(new THREE.SphereGeometry(0.05, 16, 12), M({ color: 0x0c0c0e, roughness: 1 })); foam.position.set(-side * 0.2, 0.43, -0.26); base.add(foam);
  return g;
}
function namePlate(p, a, text, sub, color) {
  const t = canvasTex(512, 128, (g, w, h) => {
    g.fillStyle = '#0b0d14'; g.fillRect(0, 0, w, h); g.fillStyle = color; g.fillRect(0, 0, 14, h);
    g.fillStyle = '#fff'; g.font = '800 54px Segoe UI'; g.fillText(text, 36, 62); g.fillStyle = '#9aa7c4'; g.font = '600 28px Segoe UI'; g.fillText(sub.toUpperCase(), 36, 104);
  });
  const m = new THREE.Mesh(new THREE.PlaneGeometry(0.62, 0.155), new THREE.MeshBasicMaterial({ map: t, toneMapped: false }));
  const ang = Math.atan2(p.x - C.x, -(p.z - C.z));
  const q = arcPt(ang, RD_IN - 0.02, 0.7); m.position.copy(q); m.rotation.y = faceC(q); studio.add(m);
  return m;
}

// ------------------------------------------------------------------ presentadores (originales, procedurales)
const STYLES = {
  jarvis: { skin: 0x9fb4d8, metal: true, outfit: 0x1a2340, accent: 0x3ad1ff },
  presentadora: { skin: 0xc58c64, hair: 0x2a160d, outfit: 0xd23a6e, accent: 0xffffff },
  urbano: { skin: 0x8a5a3c, hair: 0x111111, outfit: 0xf08a1c, accent: 0xffd34d, cap: 0x14161c },
  default: { skin: 0xb88a6a, hair: 0x2b1b12, outfit: 0x3b4d7a, accent: 0xffffff },
};
class Host {
  constructor(agent, seat) {
    this.id = agent.id; this.agent = agent; this.seat = seat;
    const st = STYLES[agent.avatar] || STYLES.default;
    const color = new THREE.Color(agent.color || '#888');
    const p = seatPos(seat), face = faceC(p); // mira hacia la cámara (centro del arco)
    this.baseYaw = face;
    chair(p, face);
    micArm(p, face, seat % 2 ? 1 : -1);
    namePlate(p, face, agent.nombre, agent.funcion || '', agent.color || '#888');
    const root = new THREE.Group(); root.position.copy(p); root.rotation.y = face; studio.add(root); this.root = root;
    const skin = st.metal ? M({ color: st.skin, roughness: 0.25, metalness: 0.75 }) : M({ color: st.skin, roughness: 0.6 });
    const outfit = M({ color: st.outfit, roughness: 0.7 });
    // torso y hombros
    this.torso = new THREE.Group(); this.torso.position.y = 0.62; root.add(this.torso);
    const chest = new THREE.Mesh(new THREE.CapsuleGeometry(0.17, 0.3, 6, 16), outfit); chest.position.y = 0.34; chest.scale.set(1.08, 1, 0.68); chest.castShadow = true; this.torso.add(chest);
    if (agent.avatar === 'presentadora') { const top = new THREE.Mesh(new THREE.BoxGeometry(0.14, 0.24, 0.05), M({ color: 0xf2f2f2 })); top.position.set(0, 0.44, 0.13); this.torso.add(top); }
    if (agent.avatar === 'urbano') { const chain = new THREE.Mesh(new THREE.TorusGeometry(0.1, 0.012, 8, 24), M({ color: 0xffd34d, metalness: 1, roughness: 0.25 })); chain.position.set(0, 0.47, 0.12); chain.rotation.x = 1.25; this.torso.add(chain); }
    if (st.metal) { const core = new THREE.Mesh(new THREE.CircleGeometry(0.05, 24), glow(st.accent, 3)); core.position.set(0, 0.42, 0.15); this.torso.add(core); this.chestCore = core; }
    const neck = new THREE.Mesh(new THREE.CylinderGeometry(0.055, 0.065, 0.12, 12), skin); neck.position.y = 0.66; this.torso.add(neck);
    // cabeza
    this.head = new THREE.Group(); this.head.position.y = 0.82; this.torso.add(this.head);
    const skull = new THREE.Mesh(new THREE.SphereGeometry(0.15, 32, 24), skin); skull.scale.set(0.92, 1.08, 0.98); skull.castShadow = true; this.head.add(skull);
    for (const sx of [-1, 1]) { const ear = new THREE.Mesh(new THREE.SphereGeometry(0.03, 12, 8), skin); ear.position.set(sx * 0.137, 0, 0); ear.scale.set(0.5, 1, 0.8); this.head.add(ear); }
    const nose = new THREE.Mesh(new THREE.ConeGeometry(0.022, 0.06, 10), skin); nose.position.set(0, -0.005, 0.15); nose.rotation.x = Math.PI / 2 + 0.25; this.head.add(nose);
    // ojos con párpados (parpadeo) y pupilas (mirada)
    this.eyes = []; this.lids = [];
    for (const sx of [-1, 1]) {
      const white = new THREE.Mesh(new THREE.SphereGeometry(0.026, 16, 12), st.metal ? glow(st.accent, 2.4) : M({ color: 0xf4f1ea, roughness: 0.3 }));
      white.position.set(sx * 0.052, 0.035, 0.123); this.head.add(white);
      const pupil = new THREE.Mesh(new THREE.SphereGeometry(0.013, 12, 10), st.metal ? glow(0xffffff, 3) : M({ color: 0x1a120c, roughness: 0.2 }));
      pupil.position.set(0, 0, 0.018); white.add(pupil); this.eyes.push(pupil);
      const lid = new THREE.Mesh(new THREE.SphereGeometry(0.0285, 16, 8, 0, TAU, 0, Math.PI / 2), skin); lid.position.copy(white.position); lid.rotation.x = -0.2; lid.scale.y = 0.15; this.head.add(lid); this.lids.push(lid);
    }
    // cejas (expresión)
    this.brows = [];
    for (const sx of [-1, 1]) { const b = new THREE.Mesh(new THREE.BoxGeometry(0.05, 0.009, 0.012), M({ color: st.hair || 0x334, roughness: 0.8 })); b.position.set(sx * 0.052, 0.077, 0.13); this.head.add(b); this.brows.push(b); }
    // boca: se abre con el nivel real de su voz
    this.mouth = new THREE.Mesh(new THREE.SphereGeometry(0.03, 16, 10), M({ color: 0x2a0d0d, roughness: 0.6 })); this.mouth.position.set(0, -0.065, 0.128); this.mouth.scale.set(1.3, 0.12, 0.45); this.head.add(this.mouth);
    this.lip = new THREE.Mesh(new THREE.TorusGeometry(0.03, 0.006, 6, 20), M({ color: st.metal ? 0x6c86b8 : 0x8a4b45, roughness: 0.5 })); this.lip.position.copy(this.mouth.position); this.lip.scale.set(1.25, 0.25, 1); this.head.add(this.lip);
    if (st.metal) { const visor = new THREE.Mesh(new THREE.TorusGeometry(0.155, 0.008, 8, 48, Math.PI), glow(st.accent, 2.6)); visor.rotation.z = Math.PI; visor.position.y = 0.045; visor.rotation.x = 0.1; this.head.add(visor); }
    if (st.hair && agent.avatar === 'presentadora') {
      const hair = new THREE.Mesh(new THREE.SphereGeometry(0.166, 24, 16, 0, TAU, 0, Math.PI * 0.42), M({ color: st.hair, roughness: 0.75 })); hair.position.set(0, 0.025, -0.012); hair.rotation.x = -0.5; this.head.add(hair);
      const bob = new THREE.Mesh(new THREE.SphereGeometry(0.17, 20, 14), M({ color: st.hair, roughness: 0.75 })); bob.scale.set(1.04, 0.95, 0.7); bob.position.set(0, -0.03, -0.075); this.head.add(bob);
      for (const sx of [-1, 1]) { const ring = new THREE.Mesh(new THREE.TorusGeometry(0.014, 0.004, 6, 14), M({ color: 0xffd34d, metalness: 1, roughness: 0.2 })); ring.position.set(sx * 0.14, -0.05, 0.01); this.head.add(ring); }
    }
    if (agent.avatar === 'urbano') {
      const cap = new THREE.Mesh(new THREE.SphereGeometry(0.16, 24, 12, 0, TAU, 0, Math.PI / 2), M({ color: st.cap, roughness: 0.6 })); cap.position.set(0, 0.05, -0.02); cap.rotation.x = -0.42; this.head.add(cap);
      const brim = new THREE.Mesh(new THREE.BoxGeometry(0.19, 0.012, 0.12), M({ color: st.cap, roughness: 0.6 })); brim.position.set(0, 0.03, -0.2); brim.rotation.x = 0.25; this.head.add(brim); // gorra hacia atrás
      const beard = new THREE.Mesh(new THREE.SphereGeometry(0.135, 20, 12, 0, TAU, Math.PI * 0.55, Math.PI * 0.4), M({ color: st.hair, roughness: 0.95 })); beard.position.y = -0.005; this.head.add(beard);
    }
    // brazos: hombro → codo → mano (apoyados en la mesa; gesticulan al hablar)
    this.arms = [];
    for (const sx of [-1, 1]) {
      const sh = new THREE.Group(); sh.position.set(sx * 0.21, 0.54, 0); this.torso.add(sh);
      const up = new THREE.Mesh(new THREE.CapsuleGeometry(0.043, 0.24, 4, 10), outfit); up.position.y = -0.15; sh.add(up);
      const el = new THREE.Group(); el.position.y = -0.3; sh.add(el);
      const lo = new THREE.Mesh(new THREE.CapsuleGeometry(0.037, 0.22, 4, 10), outfit); lo.position.y = -0.13; el.add(lo);
      const hand = new THREE.Mesh(new THREE.SphereGeometry(0.045, 12, 10), skin); hand.position.y = -0.28; hand.scale.set(0.9, 1.1, 0.6); el.add(hand);
      sh.rotation.x = -0.45; sh.rotation.z = sx * 0.12; el.rotation.x = -1.15;
      this.arms.push({ sh, el, sx });
    }
    // luz de acento que se enciende con su voz
    this.rim = new THREE.PointLight(color, 0, 3.2, 1.6); this.rim.position.set(0, 1.6, 0.6); root.add(this.rim);
    this.s = { lvl: 0, mouth: 0, blinkT: 1 + Math.random() * 3, blink: 0, look: new THREE.Vector2(), gest: Math.random() * 10, nod: 0, mood: 0 };
    this.visible = true;
  }
  worldHead() { const v = new THREE.Vector3(); this.head.getWorldPosition(v); return v; }
  update(dt, t, st, lookAt) {
    const s = this.s;
    const visible = st ? st.visible !== false : true;
    if (visible !== this.visible) { this.visible = visible; this.root.visible = visible; }
    if (!visible) return;
    const lvl = st ? (st.level || 0) : 0, talking = st && st.speaking;
    s.lvl = damp(s.lvl, lvl, lvl > s.lvl ? 30 : 9, dt);
    // labios: apertura según el nivel real de su voz (con variación natural entre sílabas)
    const open = talking ? clamp(s.lvl * 1.35 + Math.abs(Math.sin(t * 17 + this.seat)) * s.lvl * 0.25, 0, 1) : 0;
    s.mouth = damp(s.mouth, open, 28, dt);
    this.mouth.scale.y = 0.12 + s.mouth * 0.95;
    this.mouth.position.y = -0.065 - s.mouth * 0.012;
    this.lip.scale.y = 0.25 + s.mouth * 0.9;
    // parpadeo
    s.blinkT -= dt;
    if (s.blinkT <= 0) { s.blink = 1; s.blinkT = 2 + Math.random() * 4; }
    s.blink = Math.max(0, s.blink - dt * 7);
    const lidS = 0.15 + (s.blink > 0.5 ? (1 - s.blink) * 2 : s.blink * 2) * 0.95;
    for (const l of this.lids) l.scale.y = lidS;
    // mirada y cabeza: hacia quien habla (o hacia la cámara si habla él)
    const hp = this.worldHead();
    const target = lookAt || new THREE.Vector3(0, 1.5, 6);
    const d = target.clone().sub(hp);
    const yaw = Math.atan2(d.x, d.z) - this.root.rotation.y, pitch = Math.atan2(d.y, Math.hypot(d.x, d.z));
    this.head.rotation.y = damp(this.head.rotation.y, clamp(yaw, -0.9, 0.9) * 0.75, 4, dt);
    this.head.rotation.x = damp(this.head.rotation.x, -pitch * 0.5 + (talking ? Math.sin(t * 5.3) * 0.05 * s.lvl : 0) + Math.sin(t * 0.7 + this.seat) * 0.02, 5, dt);
    this.head.rotation.z = damp(this.head.rotation.z, talking ? Math.sin(t * 2.1 + this.seat) * 0.06 : Math.sin(t * 0.4 + this.seat) * 0.02, 3, dt);
    for (const e of this.eyes) { e.position.x = damp(e.position.x, clamp(yaw * 0.012, -0.008, 0.008), 10, dt); e.position.y = damp(e.position.y, clamp(pitch * 0.01, -0.006, 0.006), 10, dt); }
    // cejas: se levantan con el énfasis de la voz; el polémico frunce el ceño cuando habla otro
    const frown = this.agent.rol === 'debate' && !talking && lookAt ? 0.18 : 0;
    this.brows.forEach((b, i) => { const sx = i ? 1 : -1; b.position.y = damp(b.position.y, 0.077 + s.lvl * 0.012 - frown * 0.01, 10, dt); b.rotation.z = damp(b.rotation.z, sx * (frown * 0.9 - s.lvl * 0.2), 8, dt); });
    // respiración y torso
    this.torso.scale.y = 1 + Math.sin(t * 1.6 + this.seat) * 0.006;
    this.torso.rotation.x = damp(this.torso.rotation.x, talking ? -0.06 - s.lvl * 0.05 : 0, 3, dt);
    // gestos de conversación (manos) al hablar
    s.gest += dt * (talking ? 2.2 + s.lvl * 3 : 0.4);
    this.arms.forEach(({ sh, el, sx }, i) => {
      const act = talking ? s.lvl : 0;
      const wave = Math.sin(s.gest + i * 1.7) * act;
      sh.rotation.x = damp(sh.rotation.x, -0.45 - act * 0.55 - Math.max(0, wave) * 0.5 * (i ? 1 : 0.6), 6, dt);
      sh.rotation.z = damp(sh.rotation.z, sx * (0.12 + act * 0.25 + Math.abs(wave) * 0.12), 6, dt);
      el.rotation.x = damp(el.rotation.x, -1.15 - act * 0.45 + wave * 0.35, 7, dt);
    });
    this.rim.intensity = damp(this.rim.intensity, talking ? 6 + s.lvl * 18 : 0, 8, dt);
    if (this.chestCore) this.chestCore.material.emissiveIntensity = 2 + s.lvl * 6;
  }
}

// ------------------------------------------------------------------ silla e indicador del creador
const userSeat = 3, uPos = seatPos(userSeat), uYaw = faceC(uPos);
chair(uPos, uYaw); micArm(uPos, uYaw, 1);
const userScreenTex = canvasTex(512, 300, () => {});
const userScreen = new THREE.Mesh(new THREE.PlaneGeometry(0.75, 0.44), new THREE.MeshBasicMaterial({ map: userScreenTex, toneMapped: false }));
userScreen.position.set(uPos.x, 1.45, uPos.z - 0.05); userScreen.rotation.y = uYaw; studio.add(userScreen);
namePlate(uPos, uYaw, 'TÚ', 'Creador', '#3ddc97');

// ------------------------------------------------------------------ dibujo de pantallas
let ledPhase = 0;
function drawLED(state, dt) {
  const { c, g } = ledTex.userData, w = c.width, h = c.height;
  ledPhase += dt;
  const bg = g.createLinearGradient(0, 0, w, h); bg.addColorStop(0, '#04103a'); bg.addColorStop(0.5, '#0a0620'); bg.addColorStop(1, '#2a0712');
  g.fillStyle = bg; g.fillRect(0, 0, w, h);
  // rejilla de LED
  g.globalAlpha = 0.08; g.fillStyle = '#fff';
  for (let y = 0; y < h; y += 8) g.fillRect(0, y, w, 1);
  g.globalAlpha = 1;
  // ecualizador con el nivel real de quien habla
  const lvl = state.level || 0, col = state.color || '#3a7bff';
  for (let i = 0; i < 48; i++) {
    const v = lvl * (0.4 + 0.6 * Math.abs(Math.sin(ledPhase * 6 + i * 0.7))) + 0.04;
    const bh = v * h * 0.55, x = 60 + i * ((w - 120) / 48);
    g.fillStyle = col; g.globalAlpha = 0.35 + v * 0.5; g.fillRect(x, h - 60 - bh, (w - 120) / 48 - 6, bh);
  }
  g.globalAlpha = 1;
  g.textAlign = 'center';
  g.font = '900 150px Segoe UI'; g.fillStyle = '#ffffff'; g.shadowColor = '#3ad1ff'; g.shadowBlur = 30;
  g.fillText(state.title || 'LA CABINA', w / 2, 230);
  g.shadowBlur = 0; g.font = '600 52px Segoe UI'; g.fillStyle = '#c9d6ff';
  g.fillText((state.sub || '').slice(0, 52), w / 2, 320);
  if (state.speakerName) { g.font = '800 64px Segoe UI'; g.fillStyle = col; g.fillText('🎙 ' + state.speakerName, w / 2, 430); }
  // franja inferior desplazable
  g.fillStyle = '#ce1126'; g.fillRect(0, h - 56, w, 56);
  g.fillStyle = '#002d62'; g.fillRect(0, h - 56, 260, 56);
  g.fillStyle = '#fff'; g.font = '800 34px Segoe UI'; g.textAlign = 'left'; g.fillText(state.live ? 'EN VIVO' : 'JARVIS', 30, h - 17);
  const tick = (state.ticker || 'Bienvenidos a La Cabina · JARVIS dirige · Habla con nosotros por el micrófono · ');
  const tw = g.measureText(tick).width, off = (ledPhase * 120) % (tw + 80);
  g.save(); g.beginPath(); g.rect(270, h - 56, w - 270, 56); g.clip();
  for (let x = 280 - off; x < w; x += tw + 80) g.fillText(tick, x, h - 17);
  g.restore();
  ledTex.needsUpdate = true;
}
function drawSide(tex, title, body, accent) {
  const { c, g } = tex.userData, w = c.width, h = c.height;
  g.fillStyle = '#070a14'; g.fillRect(0, 0, w, h);
  g.fillStyle = accent; g.fillRect(0, 0, w, 64);
  g.fillStyle = '#fff'; g.font = '800 38px Segoe UI'; g.textAlign = 'left'; g.fillText(title, 24, 46);
  g.fillStyle = '#dfe7ff'; g.font = '600 34px Segoe UI';
  const words = (body || '').split(' '); let line = '', y = 130;
  for (const wd of words) { if (g.measureText(line + wd).width > w - 48) { g.fillText(line, 24, y); line = ''; y += 46; if (y > h - 20) break; } line += wd + ' '; }
  if (y <= h - 20) g.fillText(line, 24, y);
  tex.needsUpdate = true;
}
function drawUser(on, mic) {
  const { c, g } = userScreenTex.userData, w = c.width, h = c.height;
  g.fillStyle = on ? '#0d2a1e' : '#0b0d14'; g.fillRect(0, 0, w, h);
  g.strokeStyle = on ? '#3ddc97' : '#2a3245'; g.lineWidth = 10; g.strokeRect(5, 5, w - 10, h - 10);
  g.fillStyle = '#fff'; g.font = '800 46px Segoe UI'; g.textAlign = 'center'; g.fillText('CREADOR', w / 2, 120);
  g.fillStyle = on ? '#3ddc97' : '#7c88a6'; g.font = '600 30px Segoe UI'; g.fillText(on ? '● hablando' : 'micrófono', w / 2, 175);
  for (let i = 0; i < 20; i++) { const v = mic * Math.abs(Math.sin(i * 1.3 + performance.now() / 120)); g.fillStyle = '#3ddc97'; g.fillRect(70 + i * 19, 260 - v * 60, 12, v * 60 + 4); }
  userScreenTex.needsUpdate = true;
}

// ------------------------------------------------------------------ estado real desde el Core
let S = { agents: [], speaking: '', camera: { mode: 'auto' }, screen: {}, show: {}, user: {} };
let hosts = new Map(), online = false, failCount = 0;
function buildHosts(agents) {
  const key = agents.map((a) => a.id + a.avatar + a.nombre + a.color).join('|');
  if (key === buildHosts.key) return;
  buildHosts.key = key;
  for (const h of hosts.values()) studio.remove(h.root);
  hosts = new Map();
  // asientos: JARVIS al centro-izquierda, los demás alrededor; el último asiento es del creador
  const order = [...agents].sort((a, b) => (a.id === 'jarvis' ? -1 : b.id === 'jarvis' ? 1 : 0));
  const seats = [1, 2, 0];
  order.slice(0, 3).forEach((a, i) => hosts.set(a.id, new Host(a, seats[i])));
}
async function poll() {
  try {
    const r = await fetch('/api/jarvis/ai/stage', { cache: 'no-store' });
    S = await r.json();
    if (DEMO) { S.speaking = DEMO; S.agents.forEach((a) => { a.speaking = a.id === DEMO; a.level = a.speaking ? 0.35 + 0.35 * Math.abs(Math.sin(performance.now() / 90)) : 0; }); }
    buildHosts(S.agents || []);
    online = true; failCount = 0;
  } catch (e) {
    if (++failCount > 10) online = false;
    if (!hosts.size) buildHosts([{ id: 'jarvis', nombre: 'JARVIS', avatar: 'jarvis', color: '#5b8cff', funcion: 'Director' }, { id: 'yari', nombre: 'Yari', avatar: 'presentadora', color: '#ff5d8f', funcion: 'Noticias' }, { id: 'wilo', nombre: 'Wilo', avatar: 'urbano', color: '#ffb02e', funcion: 'Debate' }]);
  }
  setTimeout(poll, PREVIEW ? 66 : 33);
}
poll();

// ------------------------------------------------------------------ director de cámaras
const shots = {
  general: () => ({ pos: new THREE.Vector3(0, 3.1, 7.6), look: new THREE.Vector3(0, 1.7, -2.6), fov: 44 }),
  todos: () => ({ pos: new THREE.Vector3(0, 1.85, 3.0), look: new THREE.Vector3(0, 1.2, -1.4), fov: 40 }),
  pantalla: () => ({ pos: new THREE.Vector3(0, 3.3, 2.2), look: new THREE.Vector3(0, 3.5, -6.3), fov: 42 }),
  usuario: () => closeOn(uPos, uYaw),
};
function closeOn(p, yaw) {
  const head = new THREE.Vector3(p.x, 1.42, p.z);
  const dir = new THREE.Vector3(Math.sin(yaw), 0, Math.cos(yaw));
  const side = new THREE.Vector3(dir.z, 0, -dir.x).multiplyScalar(p.x > 0 ? -0.35 : 0.35); // a tres cuartos, del lado de la mesa
  return { pos: head.clone().add(dir.multiplyScalar(1.75)).add(side).add(new THREE.Vector3(0, 0.08, 0)), look: head.clone().add(new THREE.Vector3(0, -0.08, 0)), fov: 30 };
}
function closeOnHost(h) {
  const head = h.worldHead(), yaw = h.root.rotation.y;
  const dir = new THREE.Vector3(Math.sin(yaw), 0, Math.cos(yaw));
  const side = new THREE.Vector3(dir.z, 0, -dir.x).multiplyScalar(head.x > 0 ? -0.3 : 0.3);
  return { pos: head.clone().add(dir.multiplyScalar(1.95)).add(side).add(new THREE.Vector3(0, 0.06, 0)), look: head.clone().add(new THREE.Vector3(0, -0.1, 0)), fov: 32 };
}
function twoShot(a, b) {
  const pa = a.worldHead(), pb = b.worldHead(), mid = pa.clone().add(pb).multiplyScalar(0.5);
  return { pos: mid.clone().add(new THREE.Vector3(0, 0.2, 2.6)), look: mid.clone().add(new THREE.Vector3(0, -0.12, 0)), fov: 34 };
}
const cam = { pos: new THREE.Vector3(0, 3.1, 7.6), look: new THREE.Vector3(0, 1.7, -2.6), fov: 44, target: null, since: 0, lastSpeaker: '', prevSpeaker: '', quietSince: 0, kind: 'general' };
function chooseShot(t) {
  const mode = (S.camera && S.camera.mode) || 'auto', speaker = S.speaking;
  if (mode !== 'auto') {
    if (mode === 'agente' && hosts.get(S.camera.target)) { const h = hosts.get(S.camera.target); return { k: 'a:' + h.id, s: closeOnHost(h) }; }
    if (mode === 'dos' && speaker && cam.prevSpeaker && hosts.get(speaker) && hosts.get(cam.prevSpeaker)) return { k: 'dos', s: twoShot(hosts.get(speaker), hosts.get(cam.prevSpeaker)) };
    if (shots[mode]) return { k: mode, s: shots[mode]() };
    return { k: 'todos', s: shots.todos() };
  }
  // automático: plano del que habla; si nadie habla un rato, plano abierto; el creador también tiene su plano
  if (S.user && S.user.speaking) return { k: 'usuario', s: shots.usuario() };
  if (speaker && hosts.get(speaker)) {
    if (speaker !== cam.lastSpeaker) { cam.prevSpeaker = cam.lastSpeaker; cam.lastSpeaker = speaker; cam.variant = Math.random() < 0.28 && cam.prevSpeaker ? 'dos' : 'close'; }
    if (cam.variant === 'dos' && hosts.get(cam.prevSpeaker)) return { k: 'dos:' + speaker, s: twoShot(hosts.get(speaker), hosts.get(cam.prevSpeaker)) };
    const h = hosts.get(speaker); return { k: 'a:' + speaker, s: closeOnHost(h) };
  }
  return { k: t - cam.quietSince > 6 ? 'general' : 'todos', s: t - cam.quietSince > 6 ? shots.general() : shots.todos() };
}
function updateCamera(dt, t) {
  if (S.speaking || (S.user && S.user.speaking)) cam.quietSince = t;
  const c = chooseShot(t);
  if (c.k !== cam.kind && t - cam.since > 1.6) { // plano mínimo para que no salte
    const cut = Math.random() < 0.45 || c.k === 'general';
    cam.kind = c.k; cam.since = t; cam.target = c.s;
    if (cut) { cam.pos.copy(c.s.pos); cam.look.copy(c.s.look); cam.fov = c.s.fov; } // corte limpio
  }
  if (cam.target) {
    const drift = new THREE.Vector3(Math.sin(t * 0.21) * 0.12, Math.sin(t * 0.17) * 0.05, 0); // movimiento suave de grúa
    cam.pos.lerp(cam.target.pos.clone().add(drift), 1 - Math.exp(-2.2 * dt));
    cam.look.lerp(cam.target.look, 1 - Math.exp(-3 * dt));
    cam.fov = damp(cam.fov, cam.target.fov, 2.5, dt);
  }
  camera.position.copy(cam.pos); camera.lookAt(cam.look);
  if (Math.abs(camera.fov - cam.fov) > 0.01) { camera.fov = cam.fov; camera.updateProjectionMatrix(); }
}

// ------------------------------------------------------------------ rótulos HTML (calidad TV)
const $ = (id) => document.getElementById(id);
let ltShown = '';
function updateOverlay() {
  const sp = (S.agents || []).find((a) => a.id === S.speaking);
  $('live').classList.toggle('on', !!(S.show && S.show.active));
  $('nosig').style.display = online ? 'none' : 'block';
  $('topic').classList.toggle('on', !!(S.show && S.show.active && S.show.topic));
  $('topic').textContent = S.show && S.show.topic ? S.show.topic : '';
  if (sp && ltShown !== sp.id) { ltShown = sp.id; $('lt').style.setProperty('--c', sp.color); $('ltName').textContent = sp.nombre; $('ltRole').textContent = sp.funcion || ''; $('lt').classList.add('on'); }
  else if (!sp && ltShown) { ltShown = ''; $('lt').classList.remove('on'); }
}

// ------------------------------------------------------------------ bucle
let lastT = performance.now(), T0 = lastT;
let frames = 0, acc = 0, msAcc = 0, lastStats = 0, screensT = 0;
function frame() {
  requestAnimationFrame(frame);
  const t0 = performance.now();
  const nowT = performance.now(), dt = Math.min(0.1, (nowT - lastT) / 1000), t = (nowT - T0) / 1000; lastT = nowT;
  const speaker = (S.agents || []).find((a) => a.id === S.speaking);
  const speakerHost = speaker && hosts.get(speaker.id);
  for (const [id, h] of hosts) {
    const st = (S.agents || []).find((a) => a.id === id);
    const look = speakerHost && speakerHost !== h ? speakerHost.worldHead() : (S.user && S.user.speaking ? new THREE.Vector3(uPos.x, 1.5, uPos.z) : null);
    h.update(dt, t, st, look);
  }
  updateCamera(dt, t);
  screensT += dt;
  if (screensT > (PREVIEW ? 0.12 : 0.05)) {
    screensT = 0;
    drawLED({ title: S.screen && S.screen.title, sub: S.screen && S.screen.sub, live: S.screen && S.screen.live, level: speaker ? speaker.level : 0, color: speaker ? speaker.color : '#3a7bff', speakerName: speaker ? speaker.nombre : '' }, 0.05);
    drawUser(!!(S.user && S.user.speaking), (S.user && S.user.mic) || 0);
  }
  if (!frame.sideT || t - frame.sideT > 1) {
    frame.sideT = t;
    drawSide(newsTex, S.show && S.show.active ? 'EN EL AIRE' : 'NOTICIAS', S.show && S.show.topic ? S.show.topic : 'Yari trae lo confirmado; lo que no lo esté, se dice.', '#ce1126');
    drawSide(whoTex, 'AL MICRÓFONO', speaker ? speaker.nombre + ' · ' + (speaker.funcion || '') : 'La mesa escucha', speaker ? speaker.color : '#002d62');
  }
  const lv = speaker ? speaker.level : 0;
  spotCones.forEach((c, i) => { c.material.opacity = 0.035 + lv * 0.05 * (0.5 + 0.5 * Math.sin(t * 2 + i)); });
  deskStrip.material.emissive.set(speaker ? speaker.color : '#3a7bff');
  renderer.render(scene, camera);
  updateOverlay();
  // medición real de rendimiento → panel
  frames++; msAcc += performance.now() - t0; acc += dt;
  if (t - lastStats > 2) {
    const info = { fps: Math.round(frames / acc), ms: +(msAcc / frames).toFixed(2), draw_calls: renderer.info.render.calls, triangles: renderer.info.render.triangles, quality: QUALITY, w: innerWidth, h: innerHeight, preview: PREVIEW };
    frames = 0; acc = 0; msAcc = 0; lastStats = t;
    if (!PREVIEW) fetch('/api/jarvis/ai/stage/stats', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(info) }).catch(() => {});
    window.__stageStats = info;
  }
}
frame();
