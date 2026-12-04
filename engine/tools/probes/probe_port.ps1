# Shared probe networking helper (2026-11-30).
# Fixed 8899 was inside this machine's Windows/Hyper-V excluded TCP range
# (8892-8991), so jkbridge failed bind/listen before any product code ran.
# Port 0 asks the OS for a currently bindable loopback port, which also avoids
# excluded ranges. The caller must poll the actual service afterward: a free
# port at selection time is not a readiness guarantee.
function Get-ProbeFreeTcpPort {
    $listener = [System.Net.Sockets.TcpListener]::new(
        [System.Net.IPAddress]::Loopback, 0)
    try {
        $listener.Start()
        $endpoint = [System.Net.IPEndPoint]$listener.LocalEndpoint
        return $endpoint.Port
    } finally {
        $listener.Stop()
    }
}
