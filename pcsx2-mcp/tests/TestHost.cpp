#include "control/McpControl.h"
#include "server/McpHttpServer.h"
#include "server/McpServer.h"
#include <iostream>
#include <thread>

using namespace Mcp;
struct FakeBackend final : ControlBackend
{
	VmStatus Status() override
	{
		return {"paused", {"test", "TEST", ""}, 1, false};
	}
	std::vector<ControllerInfo> Controllers() override
	{
		return {{0, true, "DualShock2", {{"Cross", true}}, {"left_x"}}};
	}
	std::vector<SaveSlotInfo> SaveStates() override
	{
		return {{1, "test.p2s", false}};
	}
	std::string CheckInput() override
	{
		return {};
	}
	void ApplyInput(unsigned, const std::optional<InputState>&) override
	{
	}
	void Enqueue(std::function<void()> callback) override
	{
		callback();
	}
	void Pause(bool) override
	{
	}
	void Step(unsigned) override
	{
	}
	void CancelStep() override
	{
	}
	void Start(const BackendCommand&, Done done) override
	{
		done({}, {});
	}
};
int main(int argc, char** argv)
{
	const unsigned short port = argc > 1 ? static_cast<unsigned short>(std::stoi(argv[1])) : 8080;
	auto control = std::make_shared<Control>(std::make_shared<FakeBackend>());
	HttpServer server;
	ServerOptions options;
	options.dispatchCpu = [](auto callback) { callback(); };
	options.registerTools = [control](ToolRegistrar& registry) { RegisterAll(registry, control); };
	if (!server.Start(port, std::move(options)))
	{
		std::cerr << "Cannot start MCP server\n";
		return 1;
	}
	std::cout << "ready\n" << std::flush;
	std::string line;
	std::getline(std::cin, line);
	server.Stop();
	control->Stop();
}
