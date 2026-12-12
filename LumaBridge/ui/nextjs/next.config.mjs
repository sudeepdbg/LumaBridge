/** @type {import('next').NextConfig} */
const API = process.env.LUMABRIDGE_API || "http://localhost:8099";

const nextConfig = {
  // Proxy /api/* to the C++ engine so the browser talks to one origin.
  async rewrites() {
    return [{ source: "/api/:path*", destination: `${API}/api/:path*` }];
  },
};

export default nextConfig;
