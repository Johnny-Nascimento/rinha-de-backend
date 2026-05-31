import http from "k6/http";
import { check } from "k6";
import { SharedArray } from "k6/data";

const payloads = new SharedArray("payloads", () =>
  JSON.parse(open("../resources/example-payloads.json")).map((payload) =>
    JSON.stringify(payload),
  ),
);

export const options = {
  scenarios: {
    incremental: {
      executor: "ramping-vus",
      startVUs: 1,
      stages: [
        { duration: "10s", target: 1 },
        { duration: "20s", target: 5 },
        { duration: "20s", target: 10 },
        { duration: "20s", target: 20 },
        { duration: "10s", target: 0 },
      ],
    },
  },
  thresholds: {
    http_req_failed: ["rate<0.01"],
  },
};

const params = {
  headers: { "Content-Type": "application/json" },
  timeout: "2001ms",
};

export default function () {
  const payload = payloads[(__VU + __ITER) % payloads.length];
  const response = http.post(
    "http://host.docker.internal:9999/fraud-score",
    payload,
    params,
  );
  check(response, {
    "status is 200": (result) => result.status === 200,
    "response has approved": (result) => result.json("approved") !== undefined,
  });
}

