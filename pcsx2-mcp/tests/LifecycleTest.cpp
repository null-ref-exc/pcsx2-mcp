#include "server/McpHttpServer.h"
#include "server/McpFailure.h"
#include "tools/McpTools.h"
#include "vendor/json/nlohmann/json.hpp"
#include "vendor/mcp-sdk/cpp-mcp/common/httplib.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace Mcp;
using Json = nlohmann::json;
using namespace std::chrono_literals;

void Check(bool ok, const char* message)
{
	if (!ok)
		throw std::runtime_error(message);
}
template <class F>
void Throws(F action, const char* message)
{
	bool thrown = false;
	try
	{
		action();
	}
	catch (...)
	{
		thrown = true;
	}
	Check(thrown, message);
}
struct EchoArgs
{
	rfl::Validator<int, rfl::Minimum<0>> value;
};
struct EchoResult
{
	int value;
};
struct ImageResult
{
	int pixels;
};
void Register(ToolRegistrar& registry)
{
	registry.Register<EchoArgs, EchoResult>("echo", "Typed echo",
		[](const EchoArgs& args) { return EchoResult{args.value.get()}; }, {ExecutionThread::WorkerThread});
	registry.Register<EchoArgs, EchoResult>("throws", "Dynamic failure",
		[](const EchoArgs&) -> EchoResult { throw Failure(std::string("dynamic ") + std::to_string(42)); },
		{ExecutionThread::WorkerThread});
	registry.Register<EchoArgs, ToolReply<ImageResult>>("image", "Large image",
		[](const EchoArgs&) { return ToolReply<ImageResult>{{1}, std::string(1024 * 1024, 'A')}; },
		{ExecutionThread::WorkerThread});
}
Json Rpc(const std::string& method, Json params = Json::object())
{
	return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
}
Json Body(const httplib::Result& response)
{
	Check(bool(response), "HTTP connection failed");
	return Json::parse(response->body);
}
httplib::Headers Connect(httplib::Client& client)
{
	httplib::Headers headers{{"Accept", "application/json, text/event-stream"}};
	auto response = client.Post("/mcp", headers,
		Rpc("initialize", {{"protocolVersion", "2025-03-26"}, {"capabilities", Json::object()},
							  {"clientInfo", {{"name", "test"}, {"version", "1"}}}})
			.dump(),
		"application/json");
	Check(Body(response)["result"]["protocolVersion"] == "2025-03-26", "negotiated version");
	Check(Body(response)["result"]["capabilities"]["tools"].is_object(), "tool capability");
	const auto session = response->get_header_value("Mcp-Session-Id");
	Check(!session.empty(), "session ID");
	headers.emplace("Mcp-Session-Id", session);
	headers.emplace("MCP-Protocol-Version", "2025-03-26");
	auto initialized = Rpc("notifications/initialized");
	initialized.erase("id");
	response = client.Post("/mcp", headers, initialized.dump(), "application/json");
	Check(response && response->status == 202, "initialized notification");
	return headers;
}
void RegistryTests()
{
	struct Entry
	{
		std::string schema;
		std::function<ToolResult(std::string_view)> invoke;
	};
	std::map<std::string, Entry> entries;
	ToolRegistrar registry([&](std::string name, std::string, std::string schema, ToolOptions,
							   std::function<ToolResult(std::string_view)> invoke) {
		entries.emplace(std::move(name), Entry{std::move(schema), std::move(invoke)});
	});
	Register(registry);
	Throws([&] { Register(registry); }, "duplicate tool");
	Throws(
		[&] { registry.Register<EchoArgs, EchoResult>("bad name", "", [](const EchoArgs&) { return EchoResult{0}; }); },
		"invalid name");
	const auto& echo = entries.at("echo");
	Check(echo.schema.find("2020-12") != std::string::npos, "schema version");
	Check(!echo.invoke(R"({"value":5})").isError, "typed parse");
	Check(echo.invoke(R"({"value":-1})").isError, "typed minimum");
	Check(echo.invoke(R"({"value":"5"})").isError, "typed value");
	Check(echo.invoke(R"({})").isError, "missing value");
	Check(echo.invoke(R"({"value":5,"extra":1})").isError, "extra value");
}
unsigned short FreePort()
{
	httplib::Server probe;
	const auto port = static_cast<unsigned short>(probe.bind_to_any_port("127.0.0.1"));
	Check(port != 0, "free port allocation");
	std::thread listener([&] { probe.listen_after_bind(); });
	probe.wait_until_ready();
	probe.stop();
	listener.join();
	return port;
}
void HttpTests()
{
	httplib::Server reservation;
	reservation.set_socket_options([](auto socket) {
		int enabled = 1;
#ifdef _WIN32
		setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
#else
		setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
#endif
	});
	const auto occupied = static_cast<unsigned short>(reservation.bind_to_any_port("127.0.0.1"));
	Check(occupied != 0, "occupied test port");
	std::thread listener([&] { reservation.listen_after_bind(); });
	reservation.wait_until_ready();
	HttpServer server;
	ServerOptions options;
	options.dispatchCpu = [](auto callback) { callback(); };
	options.registerTools = Register;
	Check(!server.Start(0, options), "zero port");
	Check(!server.Start(occupied, options), "occupied port");
	reservation.stop();
	listener.join();
	auto port = FreePort();
	bool started = false;
	for (int attempt = 0; attempt < 5 && !(started = server.Start(port, options)); attempt++)
		port = FreePort();
	Check(started, "start on free port");
	for (int repeat = 0; repeat < 3; repeat++)
	{
		Check(server.Start(port, options), "start");
		Check(server.Start(port, options), "idempotent start");
		httplib::Client client("127.0.0.1", port);
		client.set_read_timeout(4, 0);
		Check(client.Get("/health")->status == 404, "no health");
		auto headers = Connect(client);
		auto send = [&](const Json& rpc) { return client.Post("/mcp", headers, rpc.dump(), "application/json"); };
		auto listed = Body(send(Rpc("tools/list")))["result"]["tools"];
		Check(listed.size() == 3, "tools/list");
		for (const auto& tool : listed)
			Check(tool["inputSchema"]["type"] == "object" &&
					  tool["inputSchema"]["$schema"] == "https://json-schema.org/draft/2020-12/schema",
				"typed schema on wire");
		Check(Body(send(Rpc("ping"))).contains("result"), "ping");
		auto call = Rpc("tools/call", {{"name", "echo"}, {"arguments", {{"value", 42}}}});
		auto result = Body(send(call))["result"];
		Check(!result.contains("structuredContent"), "no structuredContent");
		Check(Json::parse(result["content"][0]["text"].get<std::string>())["value"] == 42, "typed result");
		call["params"]["arguments"]["value"] = -1;
		Check(Body(send(call))["result"]["isError"], "invalid argument");
		call["params"]["name"] = "unknown";
		Check(Body(send(call)).contains("error"), "unknown tool");
		call["params"]["name"] = "throws";
		call["params"]["arguments"]["value"] = 1;
		result = Body(send(call))["result"];
		Check(result.value("isError", false) && result.dump().find("dynamic 42") != std::string::npos,
			("exception converted: " + result.dump()).c_str());
		call["params"]["name"] = "image";
		Check(Body(send(call))["result"]["content"][1]["data"].get<std::string>().size() == 1024 * 1024, "large image");
		Check(Body(send(Rpc("unknown")))["error"]["code"] == -32601, "unknown method");
		Check(Body(client.Post("/mcp", headers, "{", "application/json"))["error"]["code"] == -32700, "bad JSON");
		const auto rejectedStatus = [&](const httplib::Headers& bad) {
			// cpp-httplib can close a rejected keep-alive socket before the client reads it.
			// Retry only transport read failures; any HTTP response must be 403.
			for (int attempt = 0; attempt < 3; attempt++)
			{
				httplib::Client hostile("127.0.0.1", port);
				auto response = hostile.Post("/mcp", bad, Rpc("ping").dump(), "application/json");
				if (response)
					return response->status;
			}
			return -1;
		};
		auto bad = headers;
		bad.emplace("Origin", "https://evil.example");
		Check(rejectedStatus(bad) == 403, "bad origin");
		bad = headers;
		bad.emplace("Host", "evil.example");
		Check(rejectedStatus(bad) == 403, "bad host");
		auto rejected = client.Post("/mcp", headers, std::string(1024 * 1024 + 1, ' '), "application/json");
		Check(rejected && rejected->status == 413, "body limit");
		auto deleted = client.Delete("/mcp", headers);
		Check(deleted && deleted->status == 200, "delete session");
		Check(send(Rpc("ping"))->status == 404, "old session invalid");
		headers = Connect(client);
		Check(Body(send(Rpc("tools/list"))).contains("result"), "reconnect");
		server.Stop();
		server.Stop();
	}
	Check(reservation.bind_to_port("127.0.0.1", port), "port leaked");
	reservation.stop();
}
void CpuQueueTests()
{
	auto port = FreePort();
	std::mutex mutex;
	std::condition_variable ready;
	std::deque<std::function<void()>> queue;
	std::atomic<int> executed{0};
	ServerOptions options;
	options.dispatchCpu = [&](std::function<void()> callback) {
		{
			std::lock_guard lock(mutex);
			queue.push_back(std::move(callback));
		}
		ready.notify_one();
	};
	options.registerTools = [&](ToolRegistrar& registry) {
		const auto handler = [&](const EchoArgs& args) {
			++executed;
			return EchoResult{args.value.get()};
		};
		registry.Register<EchoArgs, EchoResult>(
			"timeout", "Queued timeout", handler, {ExecutionThread::CpuThread, 80ms});
		registry.Register<EchoArgs, EchoResult>(
			"stopping", "Queued shutdown", handler, {ExecutionThread::CpuThread, 10s});
	};
	HttpServer server;
	bool started = false;
	for (int attempt = 0; attempt < 5 && !(started = server.Start(port, options)); attempt++)
		port = FreePort();
	Check(started, "CPU queue server start");
	httplib::Client setup("127.0.0.1", port);
	const auto headers = Connect(setup);
	const auto call = [&](const char* name) {
		return std::async(std::launch::async, [&, name] {
			httplib::Client client("127.0.0.1", port);
			client.set_read_timeout(4, 0);
			return client.Post("/mcp", headers,
				Rpc("tools/call", {{"name", name}, {"arguments", {{"value", 1}}}}).dump(), "application/json");
		});
	};
	const auto take = [&] {
		std::unique_lock lock(mutex);
		Check(ready.wait_for(lock, 2s, [&] { return !queue.empty(); }), "CPU callback queued");
		auto callback = std::move(queue.front());
		queue.pop_front();
		return callback;
	};
	auto timed = call("timeout");
	auto late = take();
	Check(Body(timed.get())["result"]["isError"], "CPU dispatch timeout result");
	late();
	Check(executed == 0, "timed-out CPU callback did not run");
	auto stopping = call("stopping");
	late = take();
	server.Stop();
	Check(stopping.wait_for(4s) == std::future_status::ready, "stop unblocks HTTP handler");
	stopping.get();
	late();
	Check(executed == 0, "stopped CPU callback did not run");
}
int main()
{
	try
	{
		RegistryTests();
		HttpTests();
		CpuQueueTests();
		std::cout << "Typed registry and SDK transport passed\n";
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << e.what() << '\n';
		return 1;
	}
}
