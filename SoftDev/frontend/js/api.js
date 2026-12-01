// When the dashboard is served locally (run.bat), opened as localhost or through a
// private network address (e.g. from a phone), talk to the server that served
// it. Deployed builds (Vercel) keep using the production URL.
const isLocal = /^(localhost|127\.0\.0\.1|(10|192\.168|172\.(1[6-9]|2\d|3[01]))(\.\d{1,3})+)$/
    .test(location.hostname);

const API_BASE_URL = isLocal
    ? location.origin
    : "https://testing-production-3853.up.railway.app";

/**
 * Fetches the latest sensor data from the backend.
 * @returns {Promise<Object>} The sensor data object.
 */
export async function fetchSensorData() {
    const response = await fetch(`${API_BASE_URL}/api/data`);
    if (!response.ok) {
        throw response;
    }
    return await response.json();
}

/**
 * Fetches the historical sensor data from the backend.
 * @param {number} limit - How many of the newest readings to request.
 * @returns {Promise<Array>} Array of historical sensor data objects, oldest first.
 */
export async function fetchHistory(limit = 30) {
    const response = await fetch(`${API_BASE_URL}/api/history?limit=${limit}`);
    if (!response.ok) {
        throw response;
    }
    return await response.json();
}

/**
 * Fetches the ESP connection status from the backend.
 * @returns {Promise<Object>} The connection status object.
 */
export async function fetchStatus() {
    const response = await fetch(`${API_BASE_URL}/api/status`);
    if (!response.ok) {
        throw response;
    }
    return await response.json();
}

/**
 * Fetches the health status of the backend.
 * @returns {Promise<Object>} The health status object.
 */
export async function fetchHealth() {
    const response = await fetch(`${API_BASE_URL}/api/health`);
    if (!response.ok) {
        throw response;
    }
    return await response.json();
}
