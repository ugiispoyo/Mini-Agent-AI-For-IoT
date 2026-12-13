import WebSocket from "ws";
import { randomUUID } from "node:crypto";
import {
  addAudioCredit,
  completeAudioFlow,
  cancelAudioFlow,
  getAudioFlow,
} from "./audio-flow.service.js";

import { negotiateAudioProfile } from "./audio-profile.service.js";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const WS_DEBUG = process.env.WS_DEBUG === "true";

const WS_HEARTBEAT_INTERVAL_MS = Number(
  process.env.WS_HEARTBEAT_INTERVAL_MS || 15000,
);

const WS_MAX_BUFFERED_BYTES = Number(
  process.env.WS_MAX_BUFFERED_BYTES || 65536,
);

// ==========================================
// 2. CONNECTED DEVICES
// ==========================================

const devices = new Map();

let heartbeatTimer = null;

// ==========================================
// 3. LOGGER
// ==========================================

function debug(...args) {
  if (WS_DEBUG) {
    console.log("[WS]", ...args);
  }
}

// ==========================================
// 4. GET DEVICE
// ==========================================

export function getDevice(deviceId) {
  return devices.get(deviceId) || null;
}

export function isDeviceConnected(deviceId) {
  const device = getDevice(deviceId);

  return Boolean(device && device.socket.readyState === WebSocket.OPEN);
}

// ==========================================
// 5. SEND JSON EVENT
// ==========================================

export function sendDeviceEvent(deviceId, event) {
  const device = getDevice(deviceId);

  if (!device) {
    return false;
  }

  const socket = device.socket;

  if (socket.readyState !== WebSocket.OPEN) {
    return false;
  }

  if (socket.bufferedAmount > WS_MAX_BUFFERED_BYTES) {
    debug("Socket backpressure:", deviceId);

    return false;
  }

  try {
    socket.send(
      JSON.stringify({
        ...event,
        timestamp: Date.now(),
      }),
      (error) => {
        if (error) {
          debug("Send error:", error.message);
        }
      },
    );

    return true;
  } catch (error) {
    debug("Send error:", error.message);

    return false;
  }
}

// ==========================================
// 6. SEND BINARY AUDIO
// ==========================================

export function sendDeviceBinary(deviceId, data) {
  const device = getDevice(deviceId);

  if (!device) {
    return false;
  }

  const socket = device.socket;

  if (socket.readyState !== WebSocket.OPEN) {
    return false;
  }

  if (!Buffer.isBuffer(data)) {
    data = Buffer.from(data);
  }

  if (socket.bufferedAmount + data.length > WS_MAX_BUFFERED_BYTES) {
    return false;
  }

  try {
    socket.send(
      data,
      {
        binary: true,
        compress: false,
      },
      (error) => {
        if (error) {
          debug("Binary send error:", error.message);
        }
      },
    );

    return true;
  } catch (error) {
    debug("Binary send error:", error.message);

    return false;
  }
}

// ==========================================
// 7. REMOVE DEVICE
// ==========================================

function removeDevice(deviceId, connectionId) {
  const device = devices.get(deviceId);

  if (!device) {
    return;
  }

  // Prevent old connections from removing
  // a newer connection.

  if (device.connectionId !== connectionId) {
    return;
  }

  devices.delete(deviceId);

  debug("Device disconnected:", deviceId);

  debug("Connected devices:", devices.size);
}

// ==========================================
// 8. HANDLE DEVICE MESSAGE
// ==========================================

function handleDeviceMessage(device, data, isBinary) {
  device.lastSeenAt = Date.now();

  if (isBinary) {
    debug("Unexpected binary message:", data.length);

    return;
  }

  let message;

  try {
    message = JSON.parse(data.toString("utf8"));
  } catch {
    sendDeviceEvent(device.deviceId, {
      type: "error",
      message: "Invalid JSON",
    });

    return;
  }

  if (
    !message ||
    typeof message !== "object" ||
    typeof message.type !== "string"
  ) {
    return;
  }

  switch (message.type) {
    // --------------------------------------
    // Application-level ping
    // --------------------------------------

    case "ping":
      sendDeviceEvent(device.deviceId, {
        type: "pong",

        clientTimestamp: message.timestamp ?? null,
      });

      break;

    // --------------------------------------
    // DEVICE INFORMATION
    // --------------------------------------

    case "device.info": {
      try {
        if (getAudioFlow(device.deviceId)) {
          throw new Error("Cannot change profile during playback");
        }

        const audioProfile = negotiateAudioProfile(message);

        device.hardware = audioProfile.hardware;

        device.protocolVersion = 2;

        device.firmwareVersion =
          typeof message.firmwareVersion === "string"
            ? message.firmwareVersion.slice(0, 64)
            : null;

        device.freeHeap =
          Number.isSafeInteger(message.freeHeap) && message.freeHeap >= 0
            ? message.freeHeap
            : null;

        device.audioProfile = audioProfile;

        device.supportsPCMStream = true;

        console.log("[WS V2] Hardware profile negotiated:", {
          deviceId: device.deviceId,
          ...audioProfile,
        });

        sendDeviceEvent(device.deviceId, {
          type: "device.config",

          success: true,

          protocolVersion: 2,

          audio: audioProfile,
        });
      } catch (error) {
        console.error("[WS V2] Negotiation failed:", error.message);

        sendDeviceEvent(device.deviceId, {
          type: "device.config",

          success: false,

          message: error.message,
        });
      }

      break;
    }

    // --------------------------------------
    // Future audio flow control
    // --------------------------------------

    case "audio.credit": {
      const accepted = addAudioCredit({
        deviceId: device.deviceId,

        connectionId: device.connectionId,

        streamId: message.streamId,

        bytes: message.bytes,
      });

      if (!accepted) {
        debug("Invalid audio credit:", device.deviceId);
      }

      break;
    }

    // --------------------------------------
    // Future playback confirmation
    // --------------------------------------

    case "playback.completed": {
      const completed = completeAudioFlow({
        deviceId: device.deviceId,

        connectionId: device.connectionId,

        streamId: message.streamId,

        playedBytes: message.playedBytes,

        underruns: message.underruns,

        overflows: message.overflows,

        firstPCMTimeMs: message.firstPCMTimeMs,

        playbackStartTimeMs: message.playbackStartTimeMs,

        maximumBufferedBytes: message.maximumBufferedBytes,

        minimumFreeHeap: message.minimumFreeHeap,

        actualPlaybackDurationMs: message.actualPlaybackDurationMs,
      });

      console.log("[WS V2] Playback completed:", device.deviceId, completed);

      break;
    }

    default:
      debug("Unknown event:", message.type);

      break;
  }
}

// ==========================================
// 9. REGISTER DEVICE CONNECTION
// ==========================================

export function registerDevice({ deviceId, socket, ipAddress }) {
  const connectionId = randomUUID();

  const existing = devices.get(deviceId);

  // Replace older connection if the
  // same ESP8266 reconnects.

  if (existing) {
    debug("Replacing existing connection:", deviceId);
  }

  const device = {
    deviceId,

    connectionId,

    socket,

    ipAddress,

    connectedAt: Date.now(),

    lastSeenAt: Date.now(),

    isAlive: true,

    firmwareVersion: null,

    freeHeap: null,

    hardware: null,

    protocolVersion: 2,

    audioProfile: null,

    supportsPCMStream: false,
  };

  devices.set(deviceId, device);

  // ========================================
  // MESSAGE HANDLER
  // ========================================

  socket.on("message", (data, isBinary) => {
    if (getDevice(deviceId) !== device) {
      return;
    }

    try {
      handleDeviceMessage(device, data, isBinary);
    } catch (error) {
      debug("Message error:", error.message);
    }
  });

  // ========================================
  // HEARTBEAT RESPONSE
  // ========================================

  socket.on("pong", () => {
    device.isAlive = true;

    device.lastSeenAt = Date.now();
  });

  // ========================================
  // CLOSE HANDLER
  // ========================================

  socket.on("close", () => {
    cancelAudioFlow(deviceId, connectionId);

    removeDevice(deviceId, connectionId);
  });

  // ========================================
  // ERROR HANDLER
  // ========================================

  socket.on("error", (error) => {
    debug("Socket error:", deviceId, error.message);

    removeDevice(deviceId, connectionId);

    socket.terminate();
  });

  if (existing) {
    existing.socket.terminate();
  }

  debug("Device connected:", deviceId);

  debug("IP address:", ipAddress);

  debug("Connected devices:", devices.size);

  // ========================================
  // SEND CONNECTION ACKNOWLEDGEMENT
  // ========================================

  sendDeviceEvent(deviceId, {
    type: "device.connected",

    deviceId,

    connectionId,

    protocolVersion: "7.4",

    audio: {
      sampleRate: 16000,
      channels: 1,
      bitsPerSample: 16,
      format: "pcm_s16le",
    },
  });

  return device;
}

// ==========================================
// 10. HEARTBEAT
// ==========================================

export function startWebSocketHeartbeat() {
  if (heartbeatTimer) {
    return;
  }

  heartbeatTimer = setInterval(() => {
    for (const device of devices.values()) {
      const socket = device.socket;

      if (socket.readyState !== WebSocket.OPEN || !device.isAlive) {
        debug("Connection timeout:", device.deviceId);

        removeDevice(device.deviceId, device.connectionId);

        socket.terminate();

        continue;
      }

      device.isAlive = false;

      try {
        socket.ping();
      } catch {
        removeDevice(device.deviceId, device.connectionId);

        socket.terminate();
      }
    }
  }, WS_HEARTBEAT_INTERVAL_MS);

  heartbeatTimer.unref();

  debug("Heartbeat started");
}

// ==========================================
// 11. STOP WEBSOCKET SERVICE
// ==========================================

export function stopWebSocketService() {
  if (heartbeatTimer) {
    clearInterval(heartbeatTimer);

    heartbeatTimer = null;
  }

  for (const device of devices.values()) {
    device.socket.terminate();
  }

  devices.clear();

  debug("Service stopped");
}

// ==========================================
// 12. SERVICE STATUS
// ==========================================

export function getWebSocketStatus() {
  return {
    success: true,

    connectedDevices: devices.size,

    heartbeatIntervalMs: WS_HEARTBEAT_INTERVAL_MS,

    devices: Array.from(devices.values()).map((device) => ({
      deviceId: device.deviceId,

      connectionId: device.connectionId,

      connectedAt: new Date(device.connectedAt).toISOString(),

      lastSeenAt: new Date(device.lastSeenAt).toISOString(),

      firmwareVersion: device.firmwareVersion,

      freeHeap: device.freeHeap,

      bufferedAmount: device.socket.bufferedAmount,

      connected: device.socket.readyState === WebSocket.OPEN,

      hardware: device.hardware,

      protocolVersion: device.protocolVersion,

      supportsPCMStream: device.supportsPCMStream,

      audioProfile: device.audioProfile,
    })),
  };
}
