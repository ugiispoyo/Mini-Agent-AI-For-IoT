import "dotenv/config";

import { timingSafeEqual } from "node:crypto";

import {
  registerDevice,
  getWebSocketStatus,
} from "../../services/v2/websocket.service.js";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const DEVICE_TOKEN = process.env.DEVICE_TOKEN || "";

const DEBUG = process.env.WS_DEBUG === "true";

// ==========================================
// 2. TOKEN VALIDATION
// ==========================================

function isValidToken(token) {
  if (typeof token !== "string" || !token || !DEVICE_TOKEN) {
    return false;
  }

  const received = Buffer.from(token);
  const expected = Buffer.from(DEVICE_TOKEN);

  if (received.length !== expected.length) {
    return false;
  }

  return timingSafeEqual(received, expected);
}

// ==========================================
// 3. DEVICE ID VALIDATION
// ==========================================

function isValidDeviceId(deviceId) {
  return typeof deviceId === "string" && /^[a-zA-Z0-9_-]{1,64}$/.test(deviceId);
}

// ==========================================
// 4. REGISTER V2 ROUTES
// ==========================================

export default async function websocketV2Routes(app) {
  // ==========================================
  // 4.1 WEBSOCKET DEVICE CONNECTION
  // ==========================================

  app.get(
    "/ws/v2/device",
    {
      websocket: true,

      preValidation: async (request, reply) => {
        const deviceId = request.headers["x-device-id"];

        const token = request.headers["x-device-token"];

        if (!isValidToken(token)) {
          return reply.code(401).send({
            success: false,
            message: "Unauthorized",
          });
        }

        if (!isValidDeviceId(deviceId)) {
          return reply.code(400).send({
            success: false,
            message: "Invalid device ID",
          });
        }
      },
    },

    (socket, request) => {
      const deviceId = request.headers["x-device-id"];

      if (DEBUG) {
        console.log("[WS V2] Incoming connection", {
          deviceId,
          ip: request.ip,
        });
      }

      registerDevice({
        deviceId,
        socket,
        ipAddress: request.ip,
      });
    },
  );

  // ==========================================
  // 4.2 WEBSOCKET HEALTH
  // ==========================================

  app.get(
    "/api/v2/ws/health",

    async (request, reply) => {
      const token = request.headers["x-device-token"];

      if (!isValidToken(token)) {
        return reply.code(401).send({
          success: false,
          message: "Unauthorized",
        });
      }

      const status = getWebSocketStatus();

      return {
        success: true,
        protocolVersion: 2,
        ...status,
      };
    },
  );

  // ==========================================
  // 5. REGISTRATION DEBUG
  // ==========================================

  console.log("[ROUTES V2] GET /ws/v2/device registered");

  console.log("[ROUTES V2] GET /api/v2/ws/health registered");
}
