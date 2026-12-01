// When the map page is served locally (run.bat), opened as localhost or through a
// private network address (e.g. from a phone), talk to the server that served
// it. Deployed builds (Vercel) keep using the production URL.
const isLocal = /^(localhost|127\.0\.0\.1|(10|192\.168|172\.(1[6-9]|2\d|3[01]))(\.\d{1,3})+)$/
    .test(location.hostname);

const API_BASE_URL = isLocal
    ? location.origin
    : "https://testing-production-3853.up.railway.app";

/**
 * Fetches the latest device data from the backend.
 * @returns {Promise<Object>} The device data object.
 */
export async function fetchDeviceData() {
    const response = await fetch(`${API_BASE_URL}/api/data`);
    if (!response.ok) {
        throw response;
    }
    return await response.json();
}
