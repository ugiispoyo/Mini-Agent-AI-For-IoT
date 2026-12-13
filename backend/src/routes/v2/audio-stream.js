import { timingSafeEqual } from "node:crypto";

import { streamAudioToDevice } from "../../services/v2/audio-stream.service.js";

// ==========================================
// AUTHENTICATION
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

  return timingSafeEqual(
    actualBuffer,

    expectedBuffer,
  );
}

// ==========================================
// ROUTES
// ==========================================

export default async function audioStreamRoutes(app) {
  app.post(
    "/test",

    {
      schema: {
        body: {
          type: "object",

          required: ["text"],

          additionalProperties: false,

          properties: {
            text: {
              type: "string",

              minLength: 1,

              maxLength: 500,
            },
          },
        },
      },
    },

    async (request, reply) => {
      if (!isValidToken(request.headers["x-device-token"])) {
        return reply.code(401).send({
          success: false,

          message: "Unauthorized",
        });
      }

      const deviceId = request.headers["x-device-id"];

      if (
        typeof deviceId !== "string" ||
        !/^[a-zA-Z0-9_-]{1,64}$/.test(deviceId)
      ) {
        return reply.code(400).send({
          success: false,

          message: "Invalid device ID",
        });
      }

      try {
        return await streamAudioToDevice({
          deviceId,

          text: request.body.text,
        });
      } catch (error) {
        request.log.error(error);

        return reply.code(error.statusCode || 500).send({
          success: false,

          message: error.message,
        });
      }
    },
  );
}
