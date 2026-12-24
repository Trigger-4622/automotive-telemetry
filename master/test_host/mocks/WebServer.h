/**
 * @file WebServer.h
 * @brief Host mock of the Arduino core's WebServer (2.0.17): one connection at
 *        a time, parsed as the library parses it - a request read byte by byte
 *        with its waits, a body into "plain", a bare body or a form's file
 *        handed on in 1436-byte pieces - and the members PortalServer uses.
 *        Left out: chunked answers, authentication, a form's text fields.
 */
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Arduino.h"
#include "LittleFS.h"
#include "WiFi.h"

namespace sim {
/** Every route the portal has: POST or GET, and its address. */
struct HttpRoute { bool post; std::string uri; };
extern std::vector<HttpRoute> httpRoutes;
}

enum HTTPMethod { HTTP_DELETE = 0, HTTP_GET = 1, HTTP_HEAD = 2, HTTP_POST = 3, HTTP_PUT = 4, HTTP_ANY = 255 };
enum HTTPUploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
enum HTTPRawStatus { RAW_START, RAW_WRITE, RAW_END, RAW_ABORTED };
enum HTTPClientStatus { HC_NONE, HC_WAIT_READ, HC_WAIT_CLOSE };

#define HTTP_UPLOAD_BUFLEN 1436
#define HTTP_RAW_BUFLEN 1436
#define HTTP_MAX_DATA_WAIT 5000
#define HTTP_MAX_POST_WAIT 5000
#define HTTP_MAX_SEND_WAIT 5000

typedef struct {
    HTTPUploadStatus status;
    String filename, name, type;
    size_t totalSize, currentSize;
    uint8_t buf[HTTP_UPLOAD_BUFLEN];
} HTTPUpload;

typedef struct {
    HTTPRawStatus status;
    size_t totalSize, currentSize;
    uint8_t buf[HTTP_RAW_BUFLEN];
    void *data;
} HTTPRaw;

class WebServer {
public:
    typedef std::function<void(void)> THandlerFunction;
    explicit WebServer(int port = 80) : _server(port) {}
    virtual ~WebServer() {}
    void begin() { _server.begin(); }
    virtual void handleClient();
    void on(const char *uri, HTTPMethod m, THandlerFunction fn, THandlerFunction ufn = nullptr) {
        sim::httpRoutes.push_back({m == HTTP_POST, uri});
        _routes.push_back({uri, m, std::move(fn), std::move(ufn)});
    }
    void onNotFound(THandlerFunction fn) { _notFound = std::move(fn); }

    virtual WiFiClient client() { return _currentClient; }
    String arg(const char *name);
    bool hasArg(const char *name);
    void collectHeaders(const char *keys[], size_t n) { _wanted.assign(keys, keys + n); }
    String header(const char *name);

    void send(int code, const char *type, const String &content);
    void send_P(int code, const char *type, const char *content, size_t n);
    void setContentLength(size_t n) { _contentLength = n; }
    void sendHeader(const char *name, const String &value, bool first = false);
    template <typename T> size_t streamFile(T &file, const char *type) {
        setContentLength(file.size());
        send(200, type, "");
        uint8_t buf[1360];
        size_t sent = 0;
        while (file.available()) {               // the core's write(Stream &): to the end, whatever write() says
            const size_t n = file.read(buf, sizeof buf);
            sent += _currentClient.write(buf, n);
        }
        return sent;
    }

protected:
    WiFiServer       _server;
    WiFiClient       _currentClient;
    HTTPClientStatus _currentStatus = HC_NONE;
    unsigned long    _statusChange = 0;
    std::unique_ptr<HTTPUpload> _currentUpload;
    std::unique_ptr<HTTPRaw>    _currentRaw;
private:
    struct Route { std::string uri; HTTPMethod method; THandlerFunction fn, ufn; };
    static constexpr size_t LEN_NOT_SET = (size_t)-2;
    bool parseRequest();
    bool parseForm(const std::string &boundary);
    void parseArguments(const std::string &q);
    int  uploadReadByte();
    void uploadWriteByte(uint8_t b);
    void write(const std::string &s) { _currentClient.write((const uint8_t *)s.data(), s.size()); }
    std::vector<Route> _routes;
    THandlerFunction _notFound;
    const Route *_route = nullptr;
    std::vector<std::pair<std::string, std::string>> _args, _headers;
    std::vector<std::string> _wanted;
    std::string _responseHeaders;
    size_t _contentLength = LEN_NOT_SET;
};
