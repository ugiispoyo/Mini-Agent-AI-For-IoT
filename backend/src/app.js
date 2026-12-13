import "dotenv/config";

import Fastify from "fastify";
import fastifyWebsocket from "@fastify/websocket";
import conversationV2Routes from "./routes/conversation-v2.js";

// ==========================================
// 1. EXISTING ROUTES
// ==========================================

import healthRoutes from "./routes/health.js";
import audioRoutes from "./routes/audio.js";
import audioUDPRoutes from "./routes/audio-udp.js";
import agentRoutes from "./routes/agent.js";

// ==========================================
// 2. WEBSOCKET V1 ROUTES
// ==========================================

import websocketRoutes from "./routes/websocket.js";
import audioStreamRoutes from "./routes/audio-stream.js";

// ==========================================
// 3. EXISTING SERVICES
// ==========================================

import { startUDPReceiver } from "./services/udp.service.js";

import {
  startWebSocketHeartbeat,
  stopWebSocketService,
} from "./services/websocket.service.js";

// ==========================================
// 4. SERVER CONFIGURATION
// ==========================================

const HOST = process.env.HOST || "0.0.0.0";

const PORT = Number(process.env.PORT || 5005);

const UDP_PORT = Number(process.env.UDP_PORT || 5006);

const WS_ENABLED = process.env.WS_ENABLED === "true";

const WS_V2_ENABLED = process.env.WS_V2_ENABLED === "true";

const AUDIO_STREAM_ENABLED = process.env.AUDIO_STREAM_ENABLED === "true";

const AUDIO_STREAM_V2_ENABLED = process.env.AUDIO_STREAM_V2_ENABLED === "true";

const WS_MAX_PAYLOAD_BYTES = Number(process.env.WS_MAX_PAYLOAD_BYTES || 4096);

// ==========================================
// 5. FASTIFY INITIALIZATION
// ==========================================

const app = Fastify({
  logger: true,
  bodyLimit: 1500000,
});

let websocketV2Service = null;

let shuttingDown = false;

// ==========================================
// 6. BINARY CONTENT TYPE PARSER
// ==========================================

app.addContentTypeParser(
  "application/octet-stream",
  {
    parseAs: "buffer",
  },
  (request, body, done) => {
    done(null, body);
  },
);

// ==========================================
// 7. REGISTER WEBSOCKET PLUGIN
// ==========================================

async function registerWebSocketPlugin() {
  if (!WS_ENABLED && !WS_V2_ENABLED) {
    console.log("[WS] WebSocket disabled");
    return;
  }

  // Register only once for both protocols.

  await app.register(fastifyWebsocket, {
    options: {
      maxPayload: WS_MAX_PAYLOAD_BYTES,
      perMessageDeflate: false,
    },
  });

  console.log("[WS] Fastify WebSocket registered");
}

// ==========================================
// 8. REGISTER EXISTING ROUTES
// ==========================================

async function registerExistingRoutes() {
  await app.register(healthRoutes, {
    prefix: "/api/health",
  });

  await app.register(audioRoutes, {
    prefix: "/api/audio",
  });

  await app.register(audioUDPRoutes, {
    prefix: "/api/audio/udp",
  });

  await app.register(agentRoutes, {
    prefix: "/api/agent",
  });

  console.log("[ROUTES] Existing routes registered");
}

// ==========================================
// 9. REGISTER WEBSOCKET V1
// ==========================================

async function registerWebSocketV1() {
  if (!WS_ENABLED) {
    console.log("[WS V1] Disabled");
    return;
  }

  console.log("[WS V1] Registering routes...");

  // Full WebSocket and health paths
  // are defined inside websocketRoutes.

  await app.register(websocketRoutes);

  if (AUDIO_STREAM_ENABLED) {
    await app.register(audioStreamRoutes, {
      prefix: "/api/audio/stream",
    });

    console.log("[STREAM V1] /api/audio/stream/test");
  }

  console.log("[WS V1] /ws/device");

  console.log("[WS V1] /api/ws/health");

  console.log("[WS V1] Registration completed");
}

// ==========================================
// 10. REGISTER WEBSOCKET V2
// ==========================================

async function registerWebSocketV2() {
  if (!WS_V2_ENABLED) {
    console.log("[WS V2] Disabled");
    return;
  }

  console.log("[WS V2] Loading modules...");

  // Dynamic import allows V2 to be disabled
  // without loading its implementation.

  const { default: websocketV2Routes } =
    await import("./routes/v2/websocket.js");

  websocketV2Service = await import("./services/v2/websocket.service.js");

  // Do not add a prefix here.
  //
  // V2 routes already contain:
  // /ws/v2/device
  // /api/v2/ws/health

  await app.register(websocketV2Routes);

  await app.register(conversationV2Routes, {
    prefix: "/api/v2/conversation",
  });

  console.log("[WS V2] /ws/v2/device");

  console.log("[WS V2] /api/v2/ws/health");

  // Register V2 audio streaming.

  if (AUDIO_STREAM_V2_ENABLED) {
    const { default: audioStreamV2Routes } =
      await import("./routes/v2/audio-stream.js");

    await app.register(audioStreamV2Routes, {
      prefix: "/api/v2/audio/stream",
    });

    console.log("[STREAM V2] /api/v2/audio/stream/test");
  } else {
    console.log("[STREAM V2] Disabled");
  }

  console.log("[WS V2] Registration completed");
}

// ==========================================
// 11. REGISTER SHUTDOWN HOOKS
// ==========================================

function registerShutdownHooks() {
  app.addHook("preClose", async () => {
    console.log("[SYSTEM] Closing WebSocket services");

    // Stop legacy WebSocket service.

    if (WS_ENABLED) {
      await stopWebSocketService();

      console.log("[WS V1] Stopped");
    }

    // Stop V2 WebSocket service.

    if (websocketV2Service) {
      await websocketV2Service.stopWebSocketService();

      console.log("[WS V2] Stopped");
    }
  });
}

// ==========================================
// 12. PRINT CONFIGURATION
// ==========================================

function printConfiguration() {
  console.log();

  console.log("===== BACKEND CONFIGURATION =====");

  console.log("HOST:", HOST);

  console.log("PORT:", PORT);

  console.log("UDP_PORT:", UDP_PORT);

  console.log("WS_ENABLED:", WS_ENABLED);

  console.log("WS_V2_ENABLED:", WS_V2_ENABLED);

  console.log("AUDIO_STREAM_ENABLED:", AUDIO_STREAM_ENABLED);

  console.log("AUDIO_STREAM_V2_ENABLED:", AUDIO_STREAM_V2_ENABLED);

  console.log("WS_MAX_PAYLOAD_BYTES:", WS_MAX_PAYLOAD_BYTES);

  console.log(
    "DEVICE_TOKEN:",
    process.env.DEVICE_TOKEN ? "CONFIGURED" : "NOT CONFIGURED",
  );

  console.log("AI_PROVIDER:", process.env.AI_PROVIDER || "ollama");

  console.log("OLLAMA_MODEL:", process.env.OLLAMA_MODEL || "NOT CONFIGURED");

  console.log(
    "SPEECH_ENGINE_URL:",
    process.env.SPEECH_ENGINE_URL || "http://127.0.0.1:5008",
  );

  console.log("=================================");

  console.log();
}

// ==========================================
// 13. PRINT REGISTERED ROUTES
// ==========================================

function printRegisteredRoutes() {
  console.log();

  console.log("===== REGISTERED FASTIFY ROUTES =====");

  console.log(app.printRoutes());

  console.log("=====================================");

  console.log();
}

// ==========================================
// 14. VALIDATE REGISTERED ROUTES
// ==========================================

function validateRegisteredRoutes() {
  const requiredRoutes = [];

  if (WS_ENABLED) {
    requiredRoutes.push({
      method: "GET",
      url: "/ws/device",
    });

    requiredRoutes.push({
      method: "GET",
      url: "/api/ws/health",
    });

    if (AUDIO_STREAM_ENABLED) {
      requiredRoutes.push({
        method: "POST",
        url: "/api/audio/stream/test",
      });
    }
  }

  if (WS_V2_ENABLED) {
    requiredRoutes.push({
      method: "GET",
      url: "/ws/v2/device",
    });

    requiredRoutes.push({
      method: "GET",
      url: "/api/v2/ws/health",
    });

    if (AUDIO_STREAM_V2_ENABLED) {
      requiredRoutes.push({
        method: "POST",
        url: "/api/v2/audio/stream/test",
      });
    }
  }

  const missingRoutes = [];

  console.log();

  console.log("===== ROUTE VALIDATION =====");

  for (const route of requiredRoutes) {
    const exists = app.hasRoute({
      method: route.method,
      url: route.url,
    });

    console.log(`[${exists ? "PASS" : "FAIL"}]`, route.method, route.url);

    if (!exists) {
      missingRoutes.push(`${route.method} ${route.url}`);
    }
  }

  console.log("============================");

  console.log();

  if (missingRoutes.length > 0) {
    throw new Error(
      `Required routes not registered: ${missingRoutes.join(", ")}`,
    );
  }
}

// ==========================================
// 15. START WEBSOCKET HEARTBEATS
// ==========================================

function startHeartbeats() {
  if (WS_ENABLED) {
    startWebSocketHeartbeat();

    console.log("[WS V1] Heartbeat started");
  }

  if (websocketV2Service) {
    websocketV2Service.startWebSocketHeartbeat();

    console.log("[WS V2] Heartbeat started");
  }
}

// ==========================================
// 16. PRINT SERVER STATUS
// ==========================================

function printServerStatus() {
  console.log();

  console.log("===== RUMA AI AGENT BACKEND =====");

  console.log(`[HTTP] http://${HOST}:${PORT}`);

  console.log(`[UDP] Port ${UDP_PORT}`);

  console.log(`[WS V1] ${WS_ENABLED ? "ENABLED" : "DISABLED"}`);

  console.log(`[WS V2] ${WS_V2_ENABLED ? "ENABLED" : "DISABLED"}`);

  console.log(
    `[STREAM V1] ${
      WS_ENABLED && AUDIO_STREAM_ENABLED ? "ENABLED" : "DISABLED"
    }`,
  );

  console.log(
    `[STREAM V2] ${
      WS_V2_ENABLED && AUDIO_STREAM_V2_ENABLED ? "ENABLED" : "DISABLED"
    }`,
  );

  console.log("[SYSTEM] Backend ready");

  console.log("=================================");

  console.log();
}

// ==========================================
// 17. GRACEFUL SHUTDOWN
// ==========================================

async function shutdown(signal) {
  if (shuttingDown) {
    return;
  }

  shuttingDown = true;

  console.log();

  console.log(`[SYSTEM] Shutdown requested: ${signal}`);

  const forceExit = setTimeout(() => {
    console.error("[SYSTEM] Shutdown timeout");

    process.exit(1);
  }, 5000);

  forceExit.unref();

  try {
    await app.close();

    clearTimeout(forceExit);

    console.log("[SYSTEM] Backend stopped");

    process.exit(0);
  } catch (error) {
    console.error("[SYSTEM] Shutdown error:", error);

    process.exit(1);
  }
}

process.once("SIGINT", () => {
  void shutdown("SIGINT");
});

process.once("SIGTERM", () => {
  void shutdown("SIGTERM");
});

// ==========================================
// 18. START SERVER
// ==========================================

async function startServer() {
  try {
    printConfiguration();

    // WebSocket plugin must be registered
    // before WebSocket routes.

    await registerWebSocketPlugin();

    // Register existing functionality.

    await registerExistingRoutes();

    // Register both protocol versions.

    await registerWebSocketV1();

    await registerWebSocketV2();

    // Register graceful shutdown hooks.

    registerShutdownHooks();

    // Complete Fastify initialization.

    await app.ready();

    // Debug all registered routes.

    printRegisteredRoutes();

    // Ensure required routes exist
    // before starting HTTP and UDP servers.

    validateRegisteredRoutes();

    // Start existing UDP microphone receiver.

    await startUDPReceiver();

    // Start HTTP server.

    await app.listen({
      host: HOST,
      port: PORT,
    });

    // Start heartbeat services.

    startHeartbeats();

    // Print final server status.

    printServerStatus();
  } catch (error) {
    console.error();

    console.error("[SYSTEM] Failed to start backend");

    console.error(error);

    try {
      await app.close();
    } catch (closeError) {
      console.error("[SYSTEM] Cleanup error:", closeError);
    }

    process.exit(1);
  }
}

// ==========================================
// 19. RUN APPLICATION
// ==========================================

await startServer();
