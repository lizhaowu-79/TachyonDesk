// Windows unit tests for common/LocalIpc (Named Pipe JSON-RPC 2.0).

#include "../../common/LocalIpc.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace localipc;
using namespace minijson;

int main()
{
	const std::wstring pipeName = L"\\\\.\\pipe\\TachyonDesk.Agent.Test." +
		std::to_wstring(GetCurrentProcessId());

	LocalIpcServer srv;
	std::string err;
	bool started = srv.Start(pipeName, [](const std::string& method,
	                                      const Value& params,
	                                      Value& result,
	                                      std::string& errCode,
	                                      std::string& errMsg) -> bool {
		if (method == "echo") {
			result = params;
			return true;
		}
		if (method == "fail") {
			errCode = "denied_by_user";
			errMsg = "user rejected action";
			return false;
		}
		errCode = "method_not_found";
		errMsg = "unknown method";
		return false;
	}, &err);
	assert(started);

	// Test concurrent clients and large payload.
	std::vector<std::thread> threads;
	for (int i = 0; i < 4; ++i) {
		threads.emplace_back([&, i]() {
			LocalIpcClient cli;
			std::string cerr;
			if (!cli.Connect(pipeName, 3000, &cerr)) {
				std::fprintf(stderr, "worker %d connect failed: %s\n", i, cerr.c_str());
				assert(false);
			}

			Value p = Value::MakeObject();
			p.Set("worker", i);
			p.Set("msg", std::string(128 * 1024, static_cast<char>('A' + i)));
			Value res;
			std::string ec, em;
			assert(cli.Call("echo", p, res, &ec, &em));
			assert(res.Find("worker")->AsInt() == i);
			assert(res.Find("msg")->AsString().size() == 128 * 1024);

			// Error path.
			assert(!cli.Call("fail", Value::MakeObject(), res, &ec, &em));
			assert(ec == "denied_by_user");
			assert(em == "user rejected action");
		});
	}
	for (auto& t : threads)
		t.join();

	srv.Stop();
	std::printf("local_ipc_test: all passed\n");
	return 0;
}
