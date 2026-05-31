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
    throughput: {
      executor: "ramping-arrival-rate",
      startRate: 50,
      timeUnit: "1s",
      preAllocatedVUs: 100,
      maxVUs: 300,
      stages: [
        { duration: "10s", target: 100 },
        { duration: "10s", target: 200 },
        { duration: "10s", target: 300 },
        { duration: "10s", target: 400 },
        { duration: "10s", target: 500 },
        { duration: "10s", target: 0 },
      ],
    },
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
  });
}

