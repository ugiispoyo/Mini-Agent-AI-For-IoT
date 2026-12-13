import "dotenv/config";

const endpoints = [
  {
    version: "V1",
    url: "http://127.0.0.1:5005/api/ws/health",
  },
  {
    version: "V2",
    url: "http://127.0.0.1:5005/api/v2/ws/health",
  },
];

for (const endpoint of endpoints) {
  console.log(`\n===== WEBSOCKET ${endpoint.version} =====`);

  try {
    const response = await fetch(endpoint.url, {
      headers: {
        "x-device-token": process.env.DEVICE_TOKEN,
      },
    });

    const result = await response.json();

    console.log("HTTP Status:", response.status);

    console.log(JSON.stringify(result, null, 2));
  } catch (error) {
    console.error(error.message);
  }
}
