import { timingSafeEqual } from "node:crypto";

import {
  registerDevice,
  getWebSocketStatus,
} from "../services/websocket.service.js";

// ==========================================
// 1. AUTHENTICATION
// ==========================================

function isValidToken(token) {
  const expected = process.env.DEVICE_TOKEN;

  if (!expected || typeof token !== "string") {
    return false;
  }

  const actualBuffer = Buffer.from(token);

  const expectedBuffer = Buffer.from(expected);

  if (actualBuffer.length !== expectedBuffer.length) {
    return false;
  }

  return timingSafeEqual(actualBuffer, expectedBuffer);
}

// ==========================================
// 2. DEVICE VALIDATION
// ==========================================

function isValidDeviceId(deviceId) {
  return typeof deviceId === "string" && /^[a-zA-Z0-9_-]{1,64}$/.test(deviceId);
}

// ==========================================
// 3. ROUTES
// ==========================================

export default async function websocketRoutes(app) {
  // ========================================
  // WEBSOCKET DEVICE CONNECTION
  // ========================================

  app.get(
    "/ws/device",
    {
      websocket: true,

      preValidation: async (request, reply) => {
        const token = request.headers["x-device-token"];

        const deviceId = request.headers["x-device-id"];

        console.log("[WS AUTH]", {
          deviceId,
          ip: request.ip,
          tokenPresent: typeof token === "string",
          tokenValid: isValidToken(token),
          upgrade: request.headers.upgrade,
          protocol: request.headers["sec-websocket-protocol"],
        });

        if (!isValidToken(token)) {
          console.log("[WS AUTH] Invalid token");

          return reply.code(401).send({
            success: false,
            message: "Invalid device token",
          });
        }

        if (!isValidDeviceId(deviceId)) {
          console.log("[WS AUTH] Invalid device ID");

          return reply.code(400).send({
            success: false,
            message: "Invalid device ID",
          });
        }

        console.log("[WS AUTH] Accepted:", deviceId);
      },
    },

    (socket, request) => {
      registerDevice({
        deviceId: request.headers["x-device-id"],

        socket,

        ipAddress: request.ip,
      });
    },
  );

  // ========================================
  // WEBSOCKET HEALTH
  // ========================================

  app.get("/api/ws/health", async (request, reply) => {
    const token = request.headers["x-device-token"];

    if (!isValidToken(token)) {
      return reply.code(401).send({
        success: false,

        message: "Unauthorized",
      });
    }

    return getWebSocketStatus();
  });
}
