const svg = document.getElementById("floorplan-svg");
const floorOutlineLayer = document.getElementById("floor-outline-layer");
const roomLayer = document.getElementById("room-layer");
const openingLayer = document.getElementById("opening-layer");
const sensorLayer = document.getElementById("sensor-layer");
const flowLayer = document.getElementById("flow-layer");
const fireLayer = document.getElementById("fire-layer");
const labelLayer = document.getElementById("label-layer");

const panelStatusEl = document.getElementById("panel-status");
const panelSilencedEl = document.getElementById("panel-silenced");
const panelTroubleEl = document.getElementById("panel-trouble");
const panelSupervisoryEl = document.getElementById("panel-supervisory");
const simTimeEl = document.getElementById("sim-time");

const predictionNextRoomEl = document.getElementById("prediction-next-room");
const predictionSpreadTimeEl = document.getElementById("prediction-spread-time");

const selectedRoomEmptyEl = document.getElementById("selected-room-empty");
const selectedRoomPanelEl = document.getElementById("selected-room-panel");
const detailRoomNameEl = document.getElementById("detail-room-name");
const detailRoomTypeEl = document.getElementById("detail-room-type");
const detailRoomStatusEl = document.getElementById("detail-room-status");
const detailUpperTempEl = document.getElementById("detail-upper-temp");
const detailLowerTempEl = document.getElementById("detail-lower-temp");
const detailSmokeMassEl = document.getElementById("detail-smoke-mass");
const detailVisibilityEl = document.getElementById("detail-visibility");
const detailLayerHeightEl = document.getElementById("detail-layer-height");
const detailIgnitionRiskEl = document.getElementById("detail-ignition-risk");
const detailUntenabilityRiskEl = document.getElementById("detail-untenability-risk");
const detailDetectorStatusEl = document.getElementById("detail-detector-status");
const detailFireSizeEl = document.getElementById("detail-fire-size");
const detailGrowthCurveEl = document.getElementById("detail-growth-curve");
const detailHrrEl = document.getElementById("detail-hrr");
const detailIgnitionPointEl = document.getElementById("detail-ignition-point");

const detailIgniteBtn = document.getElementById("detail-ignite-btn");
const detailOfflineBtn = document.getElementById("detail-offline-btn");
const detailPullBtn = document.getElementById("detail-pull-btn");
const detailDoorToggleBtn = document.getElementById("detail-door-toggle-btn");

const candidateListEl = document.getElementById("candidate-list");
const eventLogEl = document.getElementById("event-log");

const fireSizeSelect = document.getElementById("fire-size-select");
const fireGrowthSelect = document.getElementById("fire-growth-select");
const placementModeBtn = document.getElementById("placement-mode-btn");
const placementHintEl = document.getElementById("placement-hint");
const themeToggleBtn = document.getElementById("theme-toggle");
const resetBtn = document.getElementById("reset-btn");
const hallAlarmStatusEl = document.getElementById("hall-alarm-status");
const detailHallConfirmBtn = document.getElementById("detail-hall-confirm-btn");

let appState = null;
let selectedRoomId = null;
let placementModeEnabled = false;
let eventSource = null;

const THEME_KEY = "dashboard-theme";

function getSystemTheme() {
  return window.matchMedia && window.matchMedia("(prefers-color-scheme: dark)").matches
    ? "dark"
    : "light";
}

function getStoredTheme() {
  return localStorage.getItem(THEME_KEY);
}

function getEffectiveTheme() {
  return getStoredTheme() || getSystemTheme();
}

function applyTheme(theme) {
  document.documentElement.setAttribute("data-theme", theme);
  if (themeToggleBtn) {
    const isDark = theme === "dark";
    themeToggleBtn.textContent = isDark ? "Light mode" : "Dark mode";
    themeToggleBtn.setAttribute("aria-pressed", isDark ? "true" : "false");
  }
}

function toggleTheme() {
  const nextTheme = getEffectiveTheme() === "dark" ? "light" : "dark";
  localStorage.setItem(THEME_KEY, nextTheme);
  applyTheme(nextTheme);
}

function watchSystemThemeChanges() {
  if (!window.matchMedia) return;

  const media = window.matchMedia("(prefers-color-scheme: dark)");
  const handler = () => {
    if (!getStoredTheme()) {
      applyTheme(getSystemTheme());
    }
  };

  if (media.addEventListener) {
    media.addEventListener("change", handler);
  } else if (media.addListener) {
    media.addListener(handler);
  }
}

console.log("app.js loaded v3");

function fmt(value, digits = 1) {
  if (value === null || value === undefined || Number.isNaN(Number(value))) {
    return "N/A";
  }
  return Number(value).toFixed(digits);
}

function roomClassName(displayStatus, isAdjacentAlarm = false) {
  if (isAdjacentAlarm) return "warning";

  switch (displayStatus) {
    case "Alarm":
      return "alarm";
    case "High Risk":
      return "risk";
    case "Smoke":
      return "smoke";
    case "Offline":
      return "offline";
    default:
      return "normal";
  }
}

function clamp01(value) {
  return Math.max(0, Math.min(1, value));
}

function getHeatOpacity(room) {
  return clamp01((room.state.upper_temp_c - 30) / 220);
}

function getSmokeOpacity(room) {
  return clamp01(room.state.smoke_optical_density / 0.25);
}

function getFireIntensity(room) {
  if (!room.fuel.burning || room.fuel.hrr_max_kw <= 0) return 0;
  return clamp01(room.fuel.hrr_kw / room.fuel.hrr_max_kw);
}

function getIgnitionPoint(room) {
  const gx = room.geometry.label_anchor.x;
  const gy = room.geometry.label_anchor.y;
  return {
    x: room.fuel.ignition_x ?? gx,
    y: room.fuel.ignition_y ?? gy
  };
}

function getInterfaceRatio(room) {
  const roomHeight = Math.max(0.1, room.geometry.height_m || 2.5);
  return clamp01(room.state.interface_height_m / roomHeight);
}

function updatePlacementButton() {
  if (!placementModeBtn) return;
  placementModeBtn.setAttribute("aria-pressed", placementModeEnabled ? "true" : "false");
  placementModeBtn.textContent = placementModeEnabled
    ? "Click-to-place ignition: On"
    : "Click-to-place ignition: Off";
}

function updatePlacementHint() {
  if (!placementHintEl) return;

  if (!placementModeEnabled) {
    placementHintEl.textContent = "Select a room, turn on placement mode, then click inside the room to place ignition.";
    return;
  }

  if (!selectedRoomId) {
    placementHintEl.textContent = "Placement mode is on. Select a room, then click inside it to place ignition.";
    return;
  }

  const room = getRoomById(selectedRoomId);
  placementHintEl.textContent = `Placement mode is on. Click inside ${room?.name ?? "the selected room"} to place ignition.`;
}

function getRoomById(roomId) {
  return appState?.rooms?.find((room) => room.id === roomId) || null;
}

function getAdjacentRoomIds(roomId) {
  const openings = appState?.openings || [];
  const adjacent = new Set();

  openings.forEach((opening) => {
    if (opening.from_room === roomId) adjacent.add(opening.to_room);
    if (opening.to_room === roomId) adjacent.add(opening.from_room);
  });

  return adjacent;
}

function getAlarmRoomIds() {
  const rooms = appState?.rooms || [];
  return rooms
    .filter((room) => room.display_status === "Alarm")
    .map((room) => room.id);
}

function getHallRoom() {
  const rooms = appState?.rooms || [];
  return rooms.find((room) => room.id === "hall") || null;
}

function isHallAlarmActive() {
  const hall = getHallRoom();
  if (!hall) return false;
  return (
    hall.alarm?.manual_pull_station ||
    hall.alarm?.detector_status === "Alarm" ||
    hall.alarm?.heat_detector_status === "Alarm"
  );
}

function updateHallIndicator() {
  const hallActive = isHallAlarmActive();
  if (hallAlarmStatusEl) {
    hallAlarmStatusEl.textContent = hallActive ? "On" : "Off";
  }
}

function isWarningRoom(room) {
  const alarmRoomIds = getAlarmRoomIds();

  for (const alarmRoomId of alarmRoomIds) {
    if (getAdjacentRoomIds(alarmRoomId).has(room.id)) {
      return true;
    }
  }

  return false;
}

function getDoorForSelectedRoom() {
  if (!selectedRoomId) return null;

  const openings = appState?.openings || [];
  return openings.find(
    (opening) =>
      opening.from_room === selectedRoomId ||
      opening.to_room === selectedRoomId
  ) || null;
}

function polygonPointsString(points) {
  return points.map((p) => `${p.x},${p.y}`).join(" ");
}

function pointInPolygon(point, polygon) {
  let inside = false;

  for (let i = 0, j = polygon.length - 1; i < polygon.length; j = i++) {
    const xi = polygon[i].x;
    const yi = polygon[i].y;
    const xj = polygon[j].x;
    const yj = polygon[j].y;

    const intersect =
      yi > point.y !== yj > point.y &&
      point.x < ((xj - xi) * (point.y - yi)) / ((yj - yi) || Number.EPSILON) + xi;

    if (intersect) inside = !inside;
  }

  return inside;
}

function getSvgPointFromEvent(event) {
  const pt = svg.createSVGPoint();
  pt.x = event.clientX;
  pt.y = event.clientY;
  return pt.matrixTransform(svg.getScreenCTM().inverse());
}

function updateSvgViewBox() {
  if (!svg) return;

  const floors = appState?.house?.floors || [];
  const floorPoints = floors.flatMap((floor) => floor.outline || []);

  if (!floorPoints.length) return;

  const xs = floorPoints.map((p) => p.x);
  const ys = floorPoints.map((p) => p.y);

  const minX = Math.min(...xs);
  const maxX = Math.max(...xs);
  const minY = Math.min(...ys);
  const maxY = Math.max(...ys);

  const width = Math.max(1, maxX - minX);
  const height = Math.max(1, maxY - minY);
  const padding = 0.4;

  svg.setAttribute(
    "viewBox",
    `${minX - padding} ${minY - padding} ${width + padding * 2} ${height + padding * 2}`
  );
  svg.setAttribute("preserveAspectRatio", "xMidYMid meet");
}

function renderFloorOutlines() {
  const floors = appState?.house?.floors || [];
  floorOutlineLayer.innerHTML = floors
    .map(
      (floor) => `
        <polygon
          class="floor-outline"
          points="${polygonPointsString(floor.outline)}"
        ></polygon>
      `
    )
    .join("");
}

function renderRooms() {
  const rooms = appState?.rooms || [];
  const alarmRoomIds = getAlarmRoomIds();
  const adjacentAlarmIds = new Set();

  alarmRoomIds.forEach((roomId) => {
    getAdjacentRoomIds(roomId).forEach((adjacentId) => {
      const adjacentRoom = getRoomById(adjacentId);
      if (adjacentRoom && adjacentRoom.display_status !== "Alarm") {
        adjacentAlarmIds.add(adjacentId);
      }
    });
  });

  roomLayer.innerHTML = rooms
    .map((room) => {
      const selectedClass = room.id === selectedRoomId ? "selected" : "";
      const warningClass = adjacentAlarmIds.has(room.id) ? "warning" : "";
      return `
        <polygon
          class="room ${roomClassName(room.display_status, adjacentAlarmIds.has(room.id))} ${selectedClass} ${warningClass}"
          data-room-id="${room.id}"
          points="${polygonPointsString(room.geometry.polygon)}"
          tabindex="0"
          role="button"
          aria-label="${room.name}"
        ></polygon>
      `;
    })
    .join("");
}

function renderOpenings() {
  const openings = appState?.openings || [];

  openingLayer.innerHTML = openings
    .map((opening) => {
      const [p1, p2] = opening.segment;
      const dx = p2.x - p1.x;
      const dy = p2.y - p1.y;
      const len = Math.hypot(dx, dy) || 1;
      const ux = dx / len;
      const uy = dy / len;

      const extend = 0.28;
      const x1 = p1.x - ux * extend;
      const y1 = p1.y - uy * extend;
      const x2 = p2.x + ux * extend;
      const y2 = p2.y + uy * extend;

      const stroke = opening.is_open ? "#059669" : "#dc2626";
      const dash = opening.is_open ? "" : `stroke-dasharray="0.18 0.10"`;

      return `
        <g class="opening-group" data-opening-id="${opening.id}" pointer-events="all" style="cursor:pointer;">
          <line
          x1="${x1}"
          y1="${y1}"
          x2="${x2}"
          y2="${y2}"
          stroke="transparent"
          stroke-width="2.2"
          stroke-linecap="round"
          vector-effect="non-scaling-stroke"
          pointer-events="stroke"
        ></line>

          <line
            x1="${x1}"
            y1="${y1}"
            x2="${x2}"
            y2="${y2}"
            stroke="white"
            stroke-width="0.34"
            stroke-linecap="round"
            vector-effect="non-scaling-stroke"
            pointer-events="none"
          ></line>

          <line
            class="opening ${opening.is_open ? "open" : "closed"}"
            x1="${x1}"
            y1="${y1}"
            x2="${x2}"
            y2="${y2}"
            stroke="${stroke}"
            stroke-width="0.20"
            stroke-linecap="round"
            vector-effect="non-scaling-stroke"
            pointer-events="none"
            ${dash}
          ></line>
        </g>
      `;
    })
    .join("");
}

function renderAll() {
  if (!appState) return;
  updateSvgViewBox();
  renderFloorOutlines();
  renderRooms();
  renderSensors();
  renderFlows();
  renderFireLayer();
  renderLabels();
  renderOpenings();

  if (openingLayer?.parentNode) {
    openingLayer.parentNode.appendChild(openingLayer);
  }

  renderPredictionStrip();
  renderPanelStatus();
  renderRoomDetails();
  renderCandidateList();
  renderEventLog();
  updatePlacementButton();
  updatePlacementHint();
  updateHallIndicator();
}

function renderSensors() {
  const rooms = appState?.rooms || [];

  sensorLayer.innerHTML = rooms
    .map((room) => `
      <g class="sensor-group" data-room-id="${room.id}">
        <circle
          class="sensor ${room.alarm.offline ? "offline" : ""}"
          cx="${room.geometry.sensor_anchor.x}"
          cy="${room.geometry.sensor_anchor.y}"
          r="0.12"
        ></circle>
      </g>
    `)
    .join("");
}

function renderLabels() {
  const rooms = appState?.rooms || [];

  labelLayer.innerHTML = rooms
    .map((room) => `
      <g class="room-label-group" data-room-id="${room.id}">
        <text
          class="room-label ${isWarningRoom(room) ? "warning-label" : ""}"          x="${room.geometry.label_anchor.x}"
          y="${room.geometry.label_anchor.y}"
          text-anchor="middle"
          dominant-baseline="middle"
        >
          ${room.name}
        </text>
      </g>
    `)
    .join("");
}

function renderFlows() {
  flowLayer.innerHTML = "";
}

function renderFireLayer() {
  const rooms = appState?.rooms || [];
  const defs = [];
  const visuals = [];

  rooms.forEach((room) => {
    const fireIntensity = getFireIntensity(room);
    const heatOpacity = getHeatOpacity(room);
    const smokeOpacity = getSmokeOpacity(room);
    const ignition = getIgnitionPoint(room);
    const interfaceRatio = getInterfaceRatio(room);
    const points = polygonPointsString(room.geometry.polygon);

    const xs = room.geometry.polygon.map((p) => p.x);
    const ys = room.geometry.polygon.map((p) => p.y);
    const minX = Math.min(...xs);
    const maxX = Math.max(...xs);
    const minY = Math.min(...ys);
    const maxY = Math.max(...ys);
    const roomWidth = Math.max(0.1, maxX - minX);
    const roomHeight = Math.max(0.1, maxY - minY);
    const interfaceY = minY + (maxY - minY) * (1 - interfaceRatio);

    const clipId = `room-clip-${room.id}`;
    defs.push(`
      <clipPath id="${clipId}" clipPathUnits="userSpaceOnUse">
        <polygon points="${points}"></polygon>
      </clipPath>
    `);

    const baseSize = Math.min(roomWidth, roomHeight);

    const heatRadiusOuter = baseSize * (0.045 + 0.045 * heatOpacity);
    const heatRadiusInner = heatRadiusOuter * 0.45;

    const smokeRx = baseSize * (0.05 + 0.05 * smokeOpacity);
    const smokeRy = smokeRx * 0.6;
    const smokeCx = ignition.x;
    const smokeCy = ignition.y - Math.min(roomHeight * 0.10, 0.18);

    const previewMarker =
      placementModeEnabled && selectedRoomId === room.id
        ? `
          <circle
            class="placement-preview-ring"
            cx="${room.geometry.label_anchor.x}"
            cy="${room.geometry.label_anchor.y}"
            r="0.16"
          ></circle>
        `
        : "";

    const localizedHeat =
      heatOpacity > 0.12
        ? `
          <g clip-path="url(#${clipId})">
            <circle
              class="room-heat-overlay"
              cx="${ignition.x}"
              cy="${ignition.y}"
              r="${heatRadiusOuter}"
              fill="rgba(255,140,0,${0.05 + 0.07 * heatOpacity})"
            ></circle>
            <circle
              class="room-heat-overlay"
              cx="${ignition.x}"
              cy="${ignition.y}"
              r="${heatRadiusInner}"
              fill="rgba(255,100,0,${0.07 + 0.10 * heatOpacity})"
            ></circle>
          </g>
        `
        : "";

    const localizedSmoke =
      smokeOpacity > 0.15
        ? `
          <g clip-path="url(#${clipId})">
            <ellipse
              class="room-smoke-overlay"
              cx="${smokeCx}"
              cy="${smokeCy}"
              rx="${smokeRx}"
              ry="${smokeRy}"
              fill="rgba(40,40,40,${0.04 + 0.06 * smokeOpacity})"
            ></ellipse>
          </g>
        `
        : "";

    const fireMarker =
      fireIntensity > 0
        ? `
          <g class="fire-marker">
            <circle
              cx="${ignition.x}"
              cy="${ignition.y}"
              r="${baseSize * (0.022 + 0.018 * fireIntensity)}"
              fill="rgba(255,120,0,0.9)"
            ></circle>
            <circle
              cx="${ignition.x}"
              cy="${ignition.y - baseSize * 0.012}"
              r="${baseSize * (0.010 + 0.010 * fireIntensity)}"
              fill="rgba(255,220,120,0.95)"
            ></circle>
          </g>
        `
        : "";

    visuals.push(`
      <g class="room-visual room-visual-${room.id}">
        ${localizedHeat}
        ${localizedSmoke}
        <line
          class="room-interface-line"
          x1="${minX}"
          x2="${maxX}"
          y1="${interfaceY}"
          y2="${interfaceY}"
          stroke="rgba(220,240,255,0.18)"
          stroke-width="0.015"
          stroke-dasharray="0.05 0.04"
        ></line>
        ${previewMarker}
        ${fireMarker}
      </g>
    `);
  });

  fireLayer.innerHTML = `
    <defs>
      ${defs.join("")}
    </defs>
    ${visuals.join("")}
  `;
}

function renderPredictionStrip() {
  const prediction = appState?.prediction || {};
  const nextRoomId = prediction.most_likely_next_room;

  if (nextRoomId) {
    const room = getRoomById(nextRoomId);
    predictionNextRoomEl.textContent = room ? room.name : nextRoomId;
  } else {
    predictionNextRoomEl.textContent = "None";
  }

  predictionSpreadTimeEl.textContent =
    prediction.estimated_spread_time_s != null
      ? `${prediction.estimated_spread_time_s} s`
      : "N/A";
}

function renderPanelStatus() {
  const panel = appState?.panel || {};
  panelStatusEl.textContent = panel.status || "Unknown";
  panelSilencedEl.textContent = panel.silenced ? "Yes" : "No";
  panelTroubleEl.textContent = panel.trouble ? "Yes" : "No";
  panelSupervisoryEl.textContent = panel.sprinkler_valve_tamper ? "Yes" : "No";
  simTimeEl.textContent = `${fmt(appState?.sim?.time_s ?? 0, 1)} s`;
  updateHallIndicator();
}

function renderRoomDetails() {
  const room = selectedRoomId ? getRoomById(selectedRoomId) : null;

  if (!room) {
    selectedRoomEmptyEl.classList.remove("hidden");
    selectedRoomPanelEl.classList.add("hidden");
    updatePlacementHint();
    return;
  }

  selectedRoomEmptyEl.classList.add("hidden");
  selectedRoomPanelEl.classList.remove("hidden");

  detailRoomNameEl.textContent = room.name;
  detailRoomTypeEl.textContent = room.type;
  detailRoomStatusEl.textContent = room.display_status;
  detailUpperTempEl.textContent = `${fmt(room.state.upper_temp_c)} °C`;
  detailLowerTempEl.textContent = `${fmt(room.state.lower_temp_c)} °C`;
  detailSmokeMassEl.textContent = `${fmt(room.state.smoke_mass_kg, 2)} kg`;
  detailVisibilityEl.textContent = `${fmt(room.state.visibility_m)} m`;
  detailLayerHeightEl.textContent = `${fmt(room.state.interface_height_m)} m`;
  detailIgnitionRiskEl.textContent = fmt(room.prediction.ignition_risk, 2);
  detailUntenabilityRiskEl.textContent = fmt(room.prediction.untenability_risk, 2);
  detailDetectorStatusEl.textContent = room.alarm.offline
    ? "Offline"
    : `${room.alarm.detector_status} / ${room.alarm.heat_detector_status}`;

  detailFireSizeEl.textContent = room.fuel.scenario_size || "N/A";
  detailGrowthCurveEl.textContent = room.fuel.growth_curve || "N/A";
  detailHrrEl.textContent = `${fmt(room.fuel.hrr_kw, 1)} / ${fmt(room.fuel.hrr_max_kw, 1)} kW`;
  detailIgnitionPointEl.textContent =
    room.fuel.ignition_x != null && room.fuel.ignition_y != null
      ? `(${fmt(room.fuel.ignition_x, 0)}, ${fmt(room.fuel.ignition_y, 0)})`
      : "Default";

  if (detailDoorToggleBtn) {
  const door = getDoorForSelectedRoom();
  detailDoorToggleBtn.disabled = !door;
  detailDoorToggleBtn.textContent = door
    ? `Toggle Door (${door.is_open ? "Close" : "Open"})`
    : "No Door Available";
  }

  updatePlacementHint();
}

function renderCandidateList() {
  const candidates = appState?.prediction?.next_room_candidates || [];

  if (!candidates.length) {
    candidateListEl.innerHTML = `<div class="empty-state">No spread candidates yet.</div>`;
    return;
  }

  candidateListEl.innerHTML = candidates
    .map(
      (candidate) => `
        <article class="candidate-card">
          <div class="candidate-header">
            <strong>${candidate.room_name}</strong>
            <span>${fmt(candidate.spread_score, 2)} (${candidate.confidence})</span>
          </div>
          <p>${candidate.reason}</p>
          <p><strong>What changes it:</strong> ${candidate.counterfactual}</p>
        </article>
      `
    )
    .join("");
}

function renderEventLog() {
  const events = appState?.events || [];

  eventLogEl.innerHTML = events
    .slice()
    .reverse()
    .slice(0, 25)
    .map((event) => {
      const time = event.time_s != null ? `${fmt(event.time_s, 1)} s` : "";
      return `
        <li class="event-item severity-${event.severity || "info"}">
          <span class="event-time">${time}</span>
          <span class="event-message">${event.message}</span>
        </li>
      `;
    })
    .join("");
}

async function postAction(payload) {
  const response = await fetch("/action", {
    method: "POST",
    headers: {
      "Content-Type": "application/json"
    },
    body: JSON.stringify(payload)
  });

  const data = await response.json();

  if (data?.state) {
    appState = data.state;
    renderAll();
  }

  return data;
}

function getScenarioPayload() {
  return {
    fire_size: fireSizeSelect?.value || "medium",
    growth_curve: fireGrowthSelect?.value || null
  };
}

async function igniteRoom(roomId) {
  selectedRoomId = roomId;
  const scenario = getScenarioPayload();

  await postAction({
    action: "ignite_room",
    room_id: roomId,
    fire_size: scenario.fire_size,
    growth_curve: scenario.growth_curve
  });
}

async function igniteSelectedRoomAtPoint(x, y) {
  if (!selectedRoomId) return;

  const room = getRoomById(selectedRoomId);
  if (!room || room.alarm.offline) return;

  const point = { x, y };
  if (!pointInPolygon(point, room.geometry.polygon)) return;

  const scenario = getScenarioPayload();

  await postAction({
    action: "ignite_room",
    room_id: selectedRoomId,
    fire_size: scenario.fire_size,
    growth_curve: scenario.growth_curve,
    ignition_x: x,
    ignition_y: y
  });
}

async function activatePullStation(roomId = null) {
  const targetRoomId = roomId || "hall";
  await postAction({
    action: "pull_station",
    room_id: targetRoomId
  });
}

async function toggleSupervisory() {
  await postAction({ action: "toggle_supervisory" });
}

async function silencePanel() {
  await postAction({ action: "silence" });
}

async function pauseSimulation() {
  await postAction({ action: "pause" });
}

async function resumeSimulation() {
  await postAction({ action: "resume" });
}

async function stepSimulation() {
  await postAction({ action: "step" });
}

async function resetSystem() {
  selectedRoomId = null;
  placementModeEnabled = false;
  await postAction({ action: "reset" });
}

async function toggleDetectorOffline(roomId) {
  await postAction({
    action: "toggle_offline",
    room_id: roomId
  });
}

async function toggleOpening(openingId) {
  await postAction({
    action: "toggle_opening",
    opening_id: openingId
  });
}

function selectRoom(roomId) {
  selectedRoomId = roomId;
  renderAll();
  updateHallIndicator();
}

function handleSvgClick(event) {
  const openingTarget = event.target.closest("[data-opening-id]");
  if (openingTarget) {
    const openingId = openingTarget.getAttribute("data-opening-id");
    if (openingId) toggleOpening(openingId);
    event.stopPropagation();
    return;
  }

  const roomTarget = event.target.closest("[data-room-id]");
  if (!roomTarget) return;

  const roomId = roomTarget.getAttribute("data-room-id");
  selectRoom(roomId);

  if (!placementModeEnabled) return;

  const room = getRoomById(roomId);
  if (!room || room.alarm.offline) return;

  const svgPoint = getSvgPointFromEvent(event);
  igniteSelectedRoomAtPoint(svgPoint.x, svgPoint.y);
}

function handleSvgKeydown(event) {
  const roomTarget = event.target.closest("[data-room-id]");
  const openingTarget = event.target.closest("[data-opening-id]");

  if (event.key !== "Enter" && event.key !== " ") return;

  event.preventDefault();

  if (openingTarget) {
    toggleOpening(openingTarget.getAttribute("data-opening-id"));
    return;
  }

  if (roomTarget) {
    selectRoom(roomTarget.getAttribute("data-room-id"));
  }
}

function wireDetailButtons() {
  if (detailIgniteBtn) {
    detailIgniteBtn.addEventListener("click", () => {
      if (selectedRoomId) igniteRoom(selectedRoomId);
    });
  }

  if (detailOfflineBtn) {
    detailOfflineBtn.addEventListener("click", () => {
      if (selectedRoomId) toggleDetectorOffline(selectedRoomId);
    });
  }

  if (detailPullBtn) {
    detailPullBtn.addEventListener("click", () => {
      activatePullStation(selectedRoomId);
    });
  }

  if (detailHallConfirmBtn) {
    detailHallConfirmBtn.addEventListener("click", () => {
      activatePullStation("hall");
    });
  }

  if (detailDoorToggleBtn) {
    detailDoorToggleBtn.addEventListener("click", () => {
      const door = getDoorForSelectedRoom();
      if (!door) return;
      toggleOpening(door.id);
    });
  }
}

function wireScenarioControls() {
  if (placementModeBtn) {
    placementModeBtn.addEventListener("click", () => {
      placementModeEnabled = !placementModeEnabled;
      renderAll();
    });
  }
}

async function loadInitialState() {
  const response = await fetch("/state");
  appState = await response.json();
  renderAll();
  updateHallIndicator();
}

function connectEventStream() {
  if (eventSource) eventSource.close();

  eventSource = new EventSource("/stream");

  eventSource.onmessage = (event) => {
  try {
    appState = JSON.parse(event.data);
    renderAll();
    updateHallIndicator();
  } catch (error) {
    console.error("Failed to parse SSE payload", error);
  }
};

  eventSource.onerror = () => {
    console.warn("SSE connection lost; browser will retry automatically.");
  };
}

function exposeGlobalControls() {
  window.igniteRoom = igniteRoom;
  window.activatePullStation = activatePullStation;
  window.toggleSupervisory = toggleSupervisory;
  window.silencePanel = silencePanel;
  window.pauseSimulation = pauseSimulation;
  window.resumeSimulation = resumeSimulation;
  window.stepSimulation = stepSimulation;
  window.resetSystem = resetSystem;
}

function init() {
  applyTheme(getEffectiveTheme());
  watchSystemThemeChanges();

  wireDetailButtons();
  wireScenarioControls();

  if (themeToggleBtn) {
    themeToggleBtn.addEventListener("click", toggleTheme);
  }

  if (resetBtn) {
  resetBtn.addEventListener("click", resetSystem);
}

if (!svg) {
    console.error("Missing #floorplan-svg element.");
    return;
  }

svg.addEventListener("click", handleSvgClick);
svg.addEventListener("keydown", handleSvgKeydown);

if (openingLayer) {
  openingLayer.addEventListener("click", (event) => {
    const openingTarget = event.target.closest("[data-opening-id]");
    if (!openingTarget) return;

    const openingId = openingTarget.getAttribute("data-opening-id");
    if (openingId) toggleOpening(openingId);
    event.stopPropagation();
  });
}
  updatePlacementButton();
  updatePlacementHint();
  exposeGlobalControls();

  loadInitialState()
    .then(connectEventStream)
    .catch((error) => {
      console.error("Failed to initialize dashboard", error);
    });
}

document.addEventListener("DOMContentLoaded", init);