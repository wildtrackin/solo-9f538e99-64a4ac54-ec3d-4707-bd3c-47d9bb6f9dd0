#include "flow_core.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace flow;

namespace {

bool jsonFinite(double x) {
    // Bit-level check remains correct under -ffast-math/-ffinite-math-only,
    // where std::isfinite may be optimised under the assumption of finite inputs.
    uint64_t bits = 0;
    static_assert(sizeof(x) == sizeof(bits));
    std::memcpy(&bits, &x, sizeof(bits));
    return (bits & UINT64_C(0x7ff0000000000000)) != UINT64_C(0x7ff0000000000000);
}

std::string num(double x, int precision = 10) {
    if (!jsonFinite(x)) return "null";
    std::ostringstream o;
    o << std::fixed << std::setprecision(precision) << x;
    std::string s = o.str();
    // Keep JSON numbers compact while retaining enough numerical precision.
    if (s.find('.') != std::string::npos) {
        while (s.size() > 1 && s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return s;
}

std::string numSci(double x, int precision = 3) {
    if (!jsonFinite(x)) return "null";
    std::ostringstream o;
    o << std::setprecision(precision) << x;
    return o.str();
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::optional<double> jsonNumber(const std::string& body, const std::vector<std::string>& keys) {
    for (const std::string& key : keys) {
        std::string quoted = "\"" + key + "\"";
        size_t p = body.find(quoted);
        while (p != std::string::npos) {
            size_t colon = body.find(':', p + quoted.size());
            if (colon != std::string::npos && colon - (p + quoted.size()) <= 4) {
                size_t pos = colon + 1;
                while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) ++pos;
                if (pos < body.size() && (body[pos] == '-' || std::isdigit(static_cast<unsigned char>(body[pos])))) {
                    char* end = nullptr;
                    double v = std::strtod(body.c_str() + pos, &end);
                    if (end != body.c_str() + pos && std::isfinite(v)) return v;
                }
            }
            p = body.find(quoted, p + 1);
        }
    }
    return std::nullopt;
}

std::string gridJson(const SimResult& r) {
    std::ostringstream o;
    o << "{"
      << "\"n\":" << r.n << ","
      << "\"q\":" << num(r.q) << ","
      << "\"deltaE\":" << num(r.deltaE, 12) << ","
      << "\"totalE\":" << num(r.totalE, 12) << ","
      << "\"s\":" << num(r.s, 12) << ","
      << "\"cMin\":" << num(r.cMin, 12) << ","
      << "\"cMinFinal\":" << num(r.cMinFinal, 12) << ","
      << "\"cMinTime\":" << num(r.cMinTime, 8) << ","
      << "\"cMinI\":" << r.cMinI << ","
      << "\"cMinJ\":" << r.cMinJ << ","
      << "\"steps\":" << r.steps << ","
      << "\"reactionIntegral\":" << num(r.reactionIntegral, 12) << ","
      << "\"conservationError\":" << numSci(r.conservationError, 3) << ","
      << "\"elapsedMs\":" << num(r.elapsedMs, 3) << "}";
    return o.str();
}

std::string evalPointJson(const EvalPoint& p) {
    return "{"
           "\"q\":" + num(p.q, 6) +
           ",\"deltaE\":" + num(p.r.deltaE, 10) +
           ",\"s\":" + num(p.r.s, 10) +
           ",\"cMin\":" + num(p.r.cMin, 10) +
           ",\"feasible\":" + (p.feasible ? "true" : "false") +
           ",\"positive\":" + (p.positive ? "true" : "false") +
           ",\"steps\":" + std::to_string(p.r.steps) +
           ",\"elapsedMs\":" + num(p.r.elapsedMs, 2) + "}";
}

struct HistoryEntry {
    uint64_t id = 0;
    long long time = 0;
    std::string action;
    bool accepted = false;
    std::string status;
    double m = 0, U = 0, tau = 0, q = 0;
    double deltaE = 0, s = 1, cMin = 1, cumulativeE = 0;
    std::string message;
    std::string json() const {
        std::ostringstream o;
        o << "{"
          << "\"id\":" << id << ",\"time\":" << time
          << ",\"action\":\"" << jsonEscape(action) << "\""
          << ",\"accepted\":" << (accepted ? "true" : "false")
          << ",\"status\":\"" << jsonEscape(status) << "\""
          << ",\"m\":" << num(m, 4) << ",\"U\":" << num(U, 4)
          << ",\"tau\":" << num(tau, 4) << ",\"qStar\":" << num(q, 6)
          << ",\"deltaE\":" << num(deltaE, 8) << ",\"s\":" << num(s, 8)
          << ",\"cMin\":" << num(cMin, 8)
          << ",\"cumulativeE\":" << num(cumulativeE, 10)
          << ",\"message\":\"" << jsonEscape(message) << "\"}";
        return o.str();
    }
};

class StateStore {
public:
    explicit StateStore(std::string path) : path_(std::move(path)) { load(); }

    ConsoleState state;
    std::deque<HistoryEntry> history;
    uint64_t nextId = 1;

    void addHistory(const HistoryEntry& e) {
        history.push_back(e);
        while (history.size() > 80) history.pop_front();
    }

    std::string stateJson(bool includeField) const {
        double cMin = 1e100, cMax = -1e100, sum = 0;
        int cMinIndex = 0;
        for (size_t k = 0; k < state.c64.size(); ++k) {
            double c = state.c64[k];
            if (c < cMin) { cMin = c; cMinIndex = static_cast<int>(k); }
            cMax = std::max(cMax, c);
            sum += c;
        }
        int cMinI = cMinIndex % kFineN;
        int cMinJ = cMinIndex / kFineN;
        std::ostringstream o;
        o << "{"
          << "\"E\":" << num(state.E, 12)
          << ",\"cumulativeE\":" << num(state.E, 12)
          << ",\"s\":" << num(state.s, 12)
          << ",\"grid\":64,\"gridN\":64"
          << ",\"cMin\":" << num(cMin, 12)
          << ",\"cMax\":" << num(cMax, 12)
          << ",\"cMean\":" << num(sum / state.c64.size(), 12)
          << ",\"cMinI\":" << cMinI
          << ",\"cMinJ\":" << cMinJ
          << ",\"restartPersisted\":" << (persisted_ ? "true" : "false")
          << ",\"history\":[";
        for (size_t i = 0; i < history.size(); ++i) {
            if (i) o << ",";
            o << history[i].json();
        }
        o << "]";
        if (includeField) {
            o << ",\"c64\":[";
            for (size_t i = 0; i < state.c64.size(); ++i) {
                if (i) o << ",";
                o << num(state.c64[i], 8);
            }
            o << "]";
        }
        o << "}";
        return o.str();
    }

    void save() {
        if (path_.empty()) return;
        try {
            fs::path p(path_);
            if (p.has_parent_path()) fs::create_directories(p.parent_path());
            std::string tmp = path_ + ".tmp";
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return;
            const char magic[8] = {'F','C','F','L','O','W','0','1'};
            int32_t n = kFineN;
            out.write(magic, 8);
            out.write(reinterpret_cast<const char*>(&n), sizeof(n));
            out.write(reinterpret_cast<const char*>(&state.E), sizeof(state.E));
            out.write(reinterpret_cast<const char*>(&state.s), sizeof(state.s));
            out.write(reinterpret_cast<const char*>(state.c64.data()),
                      static_cast<std::streamsize>(state.c64.size() * sizeof(double)));
            out.close();
            fs::rename(tmp, path_);
            persisted_ = true;
        } catch (...) {
            // Persistence is best-effort; the in-memory console remains usable.
        }
    }

private:
    std::string path_;
    bool persisted_ = false;

    void load() {
        if (path_.empty()) return;
        std::ifstream in(path_, std::ios::binary);
        if (!in) return;
        char magic[8] = {};
        in.read(magic, 8);
        if (in.gcount() != 8 || std::memcmp(magic, "FCFLOW01", 8) != 0) return;
        int32_t n = 0;
        in.read(reinterpret_cast<char*>(&n), sizeof(n));
        double E = 0, s = 1;
        in.read(reinterpret_cast<char*>(&E), sizeof(E));
        in.read(reinterpret_cast<char*>(&s), sizeof(s));
        std::vector<double> c(kFineN * kFineN);
        in.read(reinterpret_cast<char*>(c.data()),
                static_cast<std::streamsize>(c.size() * sizeof(double)));
        if (!in) return;
        if (n == kFineN && std::isfinite(E) && std::isfinite(s) && s > 0) {
            state.E = E;
            state.s = s;
            state.c64 = std::move(c);
            persisted_ = true;
        }
    }
};

std::string makeError(int status, const std::string& message, const StateStore& store) {
    std::ostringstream o;
    o << "{\"ok\":false,\"accepted\":false,\"error\":\"" << jsonEscape(message)
      << "\",\"state\":" << store.stateJson(false) << "}";
    return o.str();
}

void sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return;
        sent += static_cast<size_t>(n);
    }
}

void sendResponse(int fd, int status, const std::string& contentType, const std::string& body) {
    const char* reason = "OK";
    if (status == 400) reason = "Bad Request";
    else if (status == 404) reason = "Not Found";
    else if (status == 405) reason = "Method Not Allowed";
    else if (status == 422) reason = "Unprocessable Entity";
    else if (status == 500) reason = "Internal Server Error";
    std::ostringstream h;
    h << "HTTP/1.1 " << status << " " << reason << "\r\n"
      << "Content-Type: " << contentType << "; charset=utf-8\r\n"
      << "Content-Length: " << body.size() << "\r\n"
      << "Connection: close\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
      << "Access-Control-Allow-Headers: Content-Type\r\n"
      << "Cache-Control: no-store\r\n"
      << "X-Flow-Console: C++/finite-volume\r\n\r\n";
    std::string header = h.str();
    sendAll(fd, header);
    sendAll(fd, body);
}

std::string readHttpRequest(int fd, std::string& method, std::string& target, std::string& body) {
    std::string request;
    char buffer[16384];
    size_t headerEnd = std::string::npos;
    size_t contentLength = 0;
    while (true) {
        ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        request.append(buffer, static_cast<size_t>(n));
        headerEnd = request.find("\r\n\r\n");
        if (headerEnd != std::string::npos) {
            std::string headers = request.substr(0, headerEnd);
            size_t cl = headers.find("Content-Length:");
            if (cl == std::string::npos) cl = headers.find("content-length:");
            if (cl != std::string::npos) {
                size_t eol = headers.find("\r\n", cl);
                std::string value = headers.substr(cl + 15, eol == std::string::npos ? std::string::npos : eol - cl - 15);
                contentLength = static_cast<size_t>(std::stoul(value));
            }
            size_t bodyStart = headerEnd + 4;
            while (request.size() < bodyStart + contentLength) {
                n = ::recv(fd, buffer, sizeof(buffer), 0);
                if (n <= 0) break;
                request.append(buffer, static_cast<size_t>(n));
            }
            break;
        }
        if (request.size() > 2 * 1024 * 1024) break;
    }
    if (request.empty()) return "";
    size_t eol = request.find("\r\n");
    std::string requestLine = request.substr(0, eol);
    std::istringstream line(requestLine);
    line >> method >> target;
    size_t headerEnd2 = request.find("\r\n\r\n");
    if (headerEnd2 != std::string::npos) body = request.substr(headerEnd2 + 4);
    if (body.size() > contentLength) body.resize(contentLength);
    return requestLine;
}

std::string contentTypeFor(const std::string& path) {
    if (path.find(".html") != std::string::npos) return "text/html";
    if (path.find(".js") != std::string::npos) return "application/javascript";
    if (path.find(".css") != std::string::npos) return "text/css";
    if (path.find(".json") != std::string::npos) return "application/json";
    if (path.find(".svg") != std::string::npos) return "image/svg+xml";
    if (path.find(".png") != std::string::npos) return "image/png";
    if (path.find(".ico") != std::string::npos) return "image/x-icon";
    return "application/octet-stream";
}

std::string handleSolve(const std::string& body, StateStore& store) {
    auto m = jsonNumber(body, {"m", "threshold", "min_c", "minC"});
    auto U = jsonNumber(body, {"U", "u", "voltage", "potential"});
    auto tau = jsonNumber(body, {"tau", "τ", "T", "t", "duration"});
    if (!m || !U || !tau || !validParameters(*m, *U, *tau)) {
        return makeError(400, "参数越界：需要 0<m<=0.8、0.5<=U<=1.4、0<tau<=2。", store);
    }

    OptimizeResult opt = optimizeScenario(store.state, *m, *U, *tau);
    long long now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    std::string scanJson = "[";
    for (size_t i = 0; i < opt.coarseScan.size(); ++i) {
        if (i) scanJson += ",";
        scanJson += evalPointJson(opt.coarseScan[i]);
    }
    scanJson += "]";
    std::string traceJson = "[";
    for (size_t i = 0; i < opt.fineTrace.size(); ++i) {
        if (i) traceJson += ",";
        traceJson += evalPointJson(opt.fineTrace[i]);
    }
    traceJson += "]";

    double newE = store.state.E;
    double newS = store.state.s;
    double qForHistory = std::isfinite(opt.qStar) ? opt.qStar : 0.0;
    double dEHistory = opt.accepted ? opt.fine.deltaE : 0.0;
    double sHistory = opt.accepted ? opt.fine.s : store.state.s;
    double cMinHistory = opt.accepted ? opt.fine.cMin : 0.0;

    if (opt.accepted) {
        newE = store.state.E + opt.fine.deltaE;
        newS = opt.fine.s;
    }

    std::ostringstream o;
    o << "{"
      << "\"ok\":true,"
      << "\"accepted\":" << (opt.accepted ? "true" : "false") << ","
      << "\"valid\":" << (opt.valid ? "true" : "false") << ","
      << "\"status\":\"" << jsonEscape(opt.status) << "\""
      << ",\"message\":\"" << jsonEscape(opt.message) << "\""
      << ",\"request\":{\"m\":" << num(*m, 6) << ",\"U\":" << num(*U, 6)
      << ",\"tau\":" << num(*tau, 6) << ",\"qMin\":0,\"qMax\":4}"
      << ",\"qStar\":" << num(opt.qStar, 8)
      << ",\"q_star\":" << num(opt.qStar, 8)
      << ",\"qConstraint\":" << num(opt.qConstraint, 8)
      << ",\"qEconomic\":" << num(opt.qEconomic, 8)
      << ",\"elapsedMs\":" << num(opt.elapsedMs, 2)
      << ",\"fineEvaluations\":" << opt.fineEvaluations;

    if (opt.accepted) {
        o << ",\"grids\":{\"32\":" << gridJson(opt.coarse)
          << ",\"64\":" << gridJson(opt.fine) << "}"
          << ",\"grid32\":" << gridJson(opt.coarse)
          << ",\"grid64\":" << gridJson(opt.fine)
          << ",\"table\":["
          << "{\"n\":32,\"deltaE\":" << num(opt.coarse.deltaE, 12)
          << ",\"s\":" << num(opt.coarse.s, 12)
          << ",\"cMin\":" << num(opt.coarse.cMin, 12) << "},"
          << "{\"n\":64,\"deltaE\":" << num(opt.fine.deltaE, 12)
          << ",\"s\":" << num(opt.fine.s, 12)
          << ",\"cMin\":" << num(opt.fine.cMin, 12) << "}]";
    } else {
        o << ",\"grids\":{\"32\":null,\"64\":null},\"grid32\":null,\"grid64\":null,\"table\":[]";
    }

    o << ",\"coarseScan\":" << scanJson
      << ",\"fineTrace\":" << traceJson
      << ",\"cumulativeE\":" << num(newE, 12)
      << ",\"state\":{\"E\":" << num(newE, 12) << ",\"s\":" << num(newS, 12)
      << ",\"grid\":64,\"note\":\"accepted state is committed only after success\"}";

    if (opt.accepted) {
        store.state.E = opt.fine.totalE;
        store.state.s = opt.fine.s;
        store.state.c64 = std::move(opt.fine.c);
        store.save();
        HistoryEntry e;
        e.id = store.nextId++; e.time = now; e.action = "solve";
        e.accepted = true; e.status = opt.status;
        e.m = *m; e.U = *U; e.tau = *tau; e.q = qForHistory;
        e.deltaE = dEHistory; e.s = sHistory; e.cMin = cMinHistory;
        e.cumulativeE = store.state.E; e.message = opt.message;
        store.addHistory(e);
        o << ",\"committedState\":" << store.stateJson(false);
    } else {
        HistoryEntry e;
        e.id = store.nextId++; e.time = now; e.action = "solve";
        e.accepted = false; e.status = opt.status;
        e.m = *m; e.U = *U; e.tau = *tau; e.q = qForHistory;
        e.cumulativeE = store.state.E; e.message = opt.message;
        store.addHistory(e);
        o << ",\"preservedState\":" << store.stateJson(false);
    }
    o << "}";
    return o.str();
}

std::string handleEvaluate(const std::string& body, StateStore& store) {
    auto nOpt = jsonNumber(body, {"n", "grid", "resolution"});
    auto q = jsonNumber(body, {"q", "flow", "qStar"});
    auto U = jsonNumber(body, {"U", "u"});
    auto tau = jsonNumber(body, {"tau", "τ", "T", "t"});
    auto m = jsonNumber(body, {"m", "threshold"});
    int n = nOpt ? static_cast<int>(*nOpt) : 64;
    if (!q || !U || !tau || (n != 32 && n != 64) ||
        !validParameters(m ? *m : 0.16, *U, *tau) || *q < 0 || *q > 4) {
        return makeError(400, "试算参数需要 n=32/64、q∈[0,4]、U∈[0.5,1.4]、tau∈(0,2]。", store);
    }
    SimConfig cfg;
    cfg.n = n; cfg.q = *q; cfg.U = *U; cfg.tau = *tau; cfg.s0 = store.state.s;
    if (n == 64) cfg.c0 = &store.state.c64;
    else {
        static thread_local std::vector<double> c32;
        c32 = downsample64To32(store.state.c64);
        cfg.c0 = &c32;
    }
    SimResult r = simulate(cfg);
    bool feasible = m ? (r.cMin >= *m - 1e-9) : true;
    std::ostringstream o;
    o << "{\"ok\":true,\"result\":" << gridJson(r)
      << ",\"feasible\":" << (feasible ? "true" : "false")
      << ",\"statePreserved\":true}";
    return o.str();
}

long long nowSeconds();

int runServer(int port, const std::string& webRoot, const std::string& statePath) {
    StateStore store(statePath);
    int serverFd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd < 0) { std::cerr << "socket failed: " << std::strerror(errno) << "\n"; return 1; }
    int yes = 1;
    setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(serverFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "bind failed: " << std::strerror(errno) << "\n"; return 1;
    }
    if (::listen(serverFd, 16) < 0) { std::cerr << "listen failed\n"; return 1; }
    std::cout << "Flow Distribution Console listening on http://0.0.0.0:" << port
              << " (web=" << webRoot << ", state=" << statePath << ")\n" << std::flush;

    while (true) {
        sockaddr_in client{};
        socklen_t len = sizeof(client);
        int fd = ::accept(serverFd, reinterpret_cast<sockaddr*>(&client), &len);
        if (fd < 0) continue;
        std::string method, target, body;
        readHttpRequest(fd, method, target, body);

        std::string path = target;
        std::string query;
        size_t qmark = target.find('?');
        if (qmark != std::string::npos) { path = target.substr(0, qmark); query = target.substr(qmark + 1); }

        if (method == "OPTIONS") {
            sendResponse(fd, 204, "text/plain", "");
        } else if (method == "GET" && (path == "/api/health" || path == "/health" || path == "/api/status")) {
            std::ostringstream o;
            o << "{\"ok\":true,\"service\":\"flow-distribution-console\",\"version\":\"1.0.0\","
              << "\"qRange\":[0,4],\"grids\":[32,64],\"state\":" << store.stateJson(false) << "}";
            sendResponse(fd, 200, "application/json", o.str());
        } else if (method == "GET" && (path == "/api/state" || path == "/state")) {
            bool field = query.find("field=1") != std::string::npos || query.find("field=true") != std::string::npos;
            sendResponse(fd, 200, "application/json", store.stateJson(field));
        } else if (method == "POST" && (path == "/api/solve" || path == "/api/optimize" ||
                                       path == "/api/q" || path == "/solve" || path == "/optimize" ||
                                       path == "/api/optimization" || path == "/api/flow/solve" ||
                                       path == "/api/calculate")) {
            std::string response = handleSolve(body, store);
            bool isError = response.find("\"error\"") != std::string::npos;
            sendResponse(fd, isError ? 400 : 200, "application/json", response);
        } else if (method == "POST" && (path == "/api/evaluate" || path == "/api/simulate" ||
                                       path == "/api/run" || path == "/api/try")) {
            std::string response = handleEvaluate(body, store);
            bool isError = response.find("\"error\"") != std::string::npos;
            sendResponse(fd, isError ? 400 : 200, "application/json", response);
        } else if (method == "POST" && (path == "/api/reset" || path == "/reset" ||
                                        path == "/api/reset-state" || path == "/api/tank/reset")) {
            store.state = ConsoleState{};
            store.history.clear();
            store.nextId = 1;
            store.save();
            HistoryEntry e; e.id = store.nextId++; e.time = nowSeconds(); e.action = "reset";
            e.accepted = true; e.status = "reset"; e.message = "已复位：c=s=1、E=0。";
            e.cumulativeE = 0; store.addHistory(e);
            sendResponse(fd, 200, "application/json",
                         "{\"ok\":true,\"accepted\":true,\"action\":\"reset\",\"state\":" + store.stateJson(false) + "}");
        } else if (method == "POST" && (path == "/api/refill" || path == "/refill" ||
                                        path == "/api/refill-tank" || path == "/api/tank/refill")) {
            store.state.s = 1.0;
            store.save();
            HistoryEntry e; e.id = store.nextId++; e.time = nowSeconds(); e.action = "refill_tank";
            e.accepted = true; e.status = "refilled"; e.s = 1.0;
            e.cumulativeE = store.state.E; e.message = "补罐完成：s=1，毡内 c 场与累计 E 保留。";
            store.addHistory(e);
            sendResponse(fd, 200, "application/json",
                         "{\"ok\":true,\"accepted\":true,\"action\":\"refill\",\"state\":" + store.stateJson(false) + "}");
        } else if (method == "GET" || method == "HEAD") {
            std::string rel = path;
            if (rel == "/" || rel == "/index.html") rel = "/index.html";
            if (rel.empty() || rel[0] != '/') rel = "/" + rel;
            std::string relPath = rel.substr(1);
            if (relPath.find("..") != std::string::npos) {
                sendResponse(fd, 403, "text/plain", "Forbidden");
            } else {
                fs::path root = fs::weakly_canonical(webRoot);
                fs::path file = fs::weakly_canonical(root / relPath);
                std::string rootS = root.string();
                std::string fileS = file.string();
                if (fileS.rfind(rootS, 0) != 0 || !fs::is_regular_file(file)) {
                    sendResponse(fd, 404, "text/plain", "404 Not Found");
                } else {
                    std::ifstream in(file, std::ios::binary);
                    std::ostringstream ss;
                    ss << in.rdbuf();
                    std::string content = ss.str();
                    if (method == "HEAD") content.clear();
                    sendResponse(fd, 200, contentTypeFor(fileS), content);
                }
            }
        } else {
            sendResponse(fd, 405, "text/plain", "Method Not Allowed");
        }
        ::close(fd);
    }
}

long long nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int runCheck(const std::string& outputPath) {
    ConsoleState st;
    auto commit = [&](const OptimizeResult& o) {
        st.E = o.fine.totalE;
        st.s = o.fine.s;
        st.c64 = o.fine.c;
    };

    std::ostringstream report;
    auto line = [&](const std::string& s) { report << s << "\n"; std::cout << s << "\n"; };

    line("== Flow console prescribed sequence check ==");
    OptimizeResult a = optimizeScenario(st, 0.16, 0.8, 1.5);
    line("STEP1 m=0.16 U=0.8 tau=1.5 accepted=" + std::string(a.accepted ? "true" : "false") +
         " status=" + a.status + " q*=" + num(a.qStar, 4) +
         " N32 dE=" + num(a.coarse.deltaE, 6) + " s=" + num(a.coarse.s, 6) +
         " cMin=" + num(a.coarse.cMin, 6) +
         " | N64 dE=" + num(a.fine.deltaE, 6) + " s=" + num(a.fine.s, 6) +
         " cMin=" + num(a.fine.cMin, 6) + " ms=" + num(a.elapsedMs, 1));
    if (!a.accepted) { line("STEP1 FAILED: " + a.message); return 2; }
    commit(a);

    OptimizeResult b = optimizeScenario(st, 0.16, 0.6, 1.0);
    line("STEP2 continue U=0.6 tau=1 accepted=" + std::string(b.accepted ? "true" : "false") +
         " status=" + b.status + " message=" + b.message + " ms=" + num(b.elapsedMs, 1));
    if (b.accepted) { line("STEP2 FAILED: expected rejection"); return 3; }
    if (st.E != a.fine.totalE || st.s != a.fine.s) {
        line("STEP2 FAILED: rejected solve mutated state"); return 4;
    }

    st.s = 1.0; // refill tank only; c and E retained
    line("REFILL s=1, retained E=" + num(st.E, 6) + " c64 min=" +
         num(*std::min_element(st.c64.begin(), st.c64.end()), 6));

    OptimizeResult c = optimizeScenario(st, 0.16, 0.8, 1.0);
    line("STEP3 refill U=0.8 tau=1 accepted=" + std::string(c.accepted ? "true" : "false") +
         " status=" + c.status + " q*=" + num(c.qStar, 4) +
         " N32 dE=" + num(c.coarse.deltaE, 6) + " s=" + num(c.coarse.s, 6) +
         " cMin=" + num(c.coarse.cMin, 6) +
         " | N64 dE=" + num(c.fine.deltaE, 6) + " s=" + num(c.fine.s, 6) +
         " cMin=" + num(c.fine.cMin, 6) + " ms=" + num(c.elapsedMs, 1));
    if (!c.accepted) { line("STEP3 FAILED: " + c.message); return 5; }

    bool ok = std::fabs(a.qStar - 0.78) <= 0.025 &&
              std::fabs(a.coarse.deltaE - 0.721) <= 0.008 &&
              std::fabs(a.coarse.s - 0.822) <= 0.008 &&
              !b.accepted &&
              std::fabs(c.qStar - 1.05) <= 0.025 &&
              std::fabs(c.fine.deltaE - 0.296) <= 0.008 &&
              std::fabs(c.fine.s - 0.783) <= 0.008;
    line(std::string("ANCHOR_CHECK=") + (ok ? "PASS" : "FAIL"));
    if (!outputPath.empty()) {
        std::ofstream out(outputPath);
        out << report.str();
    }
    return ok ? 0 : 6;
}

int runHealth(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return 1;
    }
    const std::string request =
        "GET /api/health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    sendAll(fd, request);
    std::string response;
    char buffer[4096];
    while (true) {
        ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        response.append(buffer, static_cast<size_t>(n));
        if (response.size() > 65536) break;
    }
    ::close(fd);
    return (response.find("200 OK") != std::string::npos &&
            response.find("\"ok\":true") != std::string::npos) ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    std::string command = argc > 1 ? argv[1] : "serve";
    if (command == "check") {
        std::string out;
        for (int i = 2; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--output" && i + 1 < argc) out = argv[++i];
            else if (arg.rfind("--output=", 0) == 0) out = arg.substr(9);
        }
        return runCheck(out);
    }
    if (command == "health") {
        int port = 8080;
        for (int i = 2; i < argc; ++i) {
            std::string arg = argv[i];
            if ((arg == "--port" || arg == "-p") && i + 1 < argc) port = std::atoi(argv[++i]);
            else if (arg.rfind("--port=", 0) == 0) port = std::atoi(arg.substr(7).c_str());
        }
        if (const char* envPort = std::getenv("PORT")) port = std::atoi(envPort);
        return runHealth(port);
    }

    int port = 8080;
    std::string webRoot = "web";
    std::string statePath = "data/state.bin";
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "serve") continue;
        if ((arg == "--port" || arg == "-p") && i + 1 < argc) port = std::atoi(argv[++i]);
        else if (arg.rfind("--port=", 0) == 0) port = std::atoi(arg.substr(7).c_str());
        else if (arg == "--web" && i + 1 < argc) webRoot = argv[++i];
        else if (arg.rfind("--web=", 0) == 0) webRoot = arg.substr(6);
        else if (arg == "--state" && i + 1 < argc) statePath = argv[++i];
        else if (arg.rfind("--state=", 0) == 0) statePath = arg.substr(8);
    }
    if (const char* envPort = std::getenv("PORT")) port = std::atoi(envPort);
    if (const char* envWeb = std::getenv("WEB_ROOT")) webRoot = envWeb;
    if (const char* envState = std::getenv("STATE_FILE")) statePath = envState;
    return runServer(port, webRoot, statePath);
}
