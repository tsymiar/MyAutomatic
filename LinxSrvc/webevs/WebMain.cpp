#include "WebMain.h"

#include "WebevApi.h"
#include "WsServe.h"
#include "Utils.h"

#include <cstdlib>
#include <cstring>

using namespace std;

int main(int argc, char** argv)
{
    int first = 1;
    while (first < argc) {
        const char* eq = strchr(argv[first], '=');
        if (eq == nullptr || eq == argv[first]) break;
        const string key(argv[first], static_cast<size_t>(eq - argv[first]));
        if (key.rfind("WEBEV_", 0) != 0) break;
        setenv(key.c_str(), eq + 1, 1);
        first++;
    }

    if (first >= argc) {
        cout << "Usage:\n " << (argv == nullptr ? "./webevs_serve" : argv[0]) << " [ port || url(http://...) ] [ ws_port ]\n";
        cout << " frontend: env WEBEV_FRONTEND=\"branch[:dir]\" (default \"gh-pages:./webevs-frontend\", 0=disable)\n";
        cout << "           env WEBEV_REPO=/path/to/repo to point at the git repository (auto-detected otherwise)\n";
        cout << " static: GET /architecture.html serves LinxSrvc/architecture.html (WEBEV_ARCH_HTML overrides)\n";
        cout << " websocket: optional 2nd arg (ws_port) or env WEBEV_WS_PORT starts a standalone libwebsockets server\n";
        cout << "actually:" << endl;
        int i = 0;
        while (i < argc) {
            cout << " " << argv[i];
            i++;
        }
        cout << endl;
        return -1;
    }

    if (isNum(argv[first])) {
        int port = atoi(argv[first]);
        int wsPort = 0;
        if (argc > first + 1 && isNum(argv[first + 1])) {
            wsPort = atoi(argv[first + 1]);
        } else {
            const char* env = getenv("WEBEV_WS_PORT");
            if (env != nullptr && isNum(env))
                wsPort = atoi(env);
        }
        // short caps at 32767, so validate the port as int before passing it on
        if (port <= 0 || port > 65535) {
            cerr << "invalid http port: " << port << " (expect 1~65535)" << endl;
            return -1;
        }
        if (wsPort != 0 && (wsPort <= 0 || wsPort > 65535)) {
            cerr << "invalid websocket port: " << wsPort << " (expect 1~65535)" << endl;
            return -1;
        }
        if (wsPort > 0) {
#ifdef WITH_WEBSOCKETS
            if (WsStartServer(wsPort) != 0)
                cerr << "websocket server not started on port " << wsPort << endl;
#else
            // Stub build: no WS server available.
            cerr << "websocket server not started: built without libwebsockets" << endl;
#endif
        }
        int served = StartServer(port);
        WsStopServer();
        if (served != 0)
            return served;
    } else {
        const char* target = argv[first];
        if (strstr(target, "://") == nullptr) {
            cerr << "not a port and not a url: '" << target << "'\n";
            cerr << "note: WEBEV_* options are env vars, e.g. WEBEV_FRONTEND=0 "
                 << (argv[0] != nullptr ? argv[0] : "./webevs_serve") << " 8080" << endl;
            return -1;
        }
        HookDetail message;
        int stat = RequestClient(target, message);
        Message("status = %d, message:\n[%s]", stat, message.msg.c_str());
    }
    cout << "Goodby webevs_serve." << endl;
    return 0;
}
