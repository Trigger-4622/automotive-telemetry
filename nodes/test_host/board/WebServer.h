/** @file WebServer.h  The page's server, asked by the tests (Arduino.h). */
#pragma once
#include "Arduino.h"

enum HTTPMethod { HTTP_GET, HTTP_POST };
enum HTTPAuthMethod { BASIC_AUTH };
enum HTTPUploadStatus { UPLOAD_FILE_START, UPLOAD_FILE_WRITE, UPLOAD_FILE_END, UPLOAD_FILE_ABORTED };
struct HTTPUpload { HTTPUploadStatus status; size_t currentSize; uint8_t buf[1436]; };
class WebServer {
public:
    explicit WebServer(int) { self = this; }
    using Fn = std::function<void()>;
    void on(const char *path, HTTPMethod m, Fn f) { _r[{path, m}] = {f, nullptr}; }
    void on(const char *path, HTTPMethod m, Fn f, Fn up) { _r[{path, m}] = {f, up}; }
    void onNotFound(Fn f) { _none = f; }
    void begin() { begun = true; }
    void handleClient() {}
    int    args() { return (int)_args.size(); }
    String argName(int i) { return String(_args[i].first); }
    String arg(int i) { return String(_args[i].second); }
    String arg(const char *n) { for (auto &a : _args) if (a.first == n) return String(a.second); return String(); }
    void   send(int code, const char *type, const char *text) { this->code = code; this->type = type; body = text; }
    void   send_P(int code, const char *type, const char *d, size_t n) { this->code = code; this->type = type; body.assign(d, n); }
    void   sendHeader(const char *k, const char *v) { head[k] = v; }
    bool   authenticate(const char *u, const char *p) { return user == u && pass == p; }
    void   requestAuthentication(HTTPAuthMethod, const char *, const char *) { code = 401; body.clear(); }
    HTTPUpload &upload() { return _up; }

    /* The tests' side. */
    int ask(HTTPMethod m, const std::string &path, std::vector<std::pair<std::string, std::string>> args = {}, const std::string *file = nullptr);
    static WebServer *self;
    int code = 0;
    std::string type, body, user, pass;
    std::map<std::string, std::string> head;
    bool begun = false;
private:
    struct Route { Fn f, up; };
    std::map<std::pair<std::string, int>, Route> _r;
    Fn _none;
    std::vector<std::pair<std::string, std::string>> _args;
    HTTPUpload _up;
};
