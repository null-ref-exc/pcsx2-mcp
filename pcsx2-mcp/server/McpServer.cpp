#include "pch.h"
#include "McpServer.h"
#include "McpHttpServer.h"
#include "emulator/McpEmulator.h"
#include "pcsx2/Host.h"

namespace Mcp
{
	namespace
	{
		HttpServer server;
		std::shared_ptr<Control> control;
		std::shared_ptr<ControlBackend> backend;
		unsigned short active_port = 0;
	} // namespace

	bool StartServer(unsigned short port, Frontend frontend)
	{
		if (control)
			return active_port == port;

		backend = CreateEmulatorBackend(std::move(frontend));
		control = std::make_shared<Control>(backend);
		Host::RunOnCPUThread([owner = control, target = backend] { AttachControl(owner, target); }, false);

		ServerOptions options;
		options.dispatchCpu = [](std::function<void()> function) { Host::RunOnCPUThread(std::move(function), false); };
		options.registerTools = [owner = control](ToolRegistrar& registry) { RegisterAll(registry, owner); };

		if (server.Start(port, std::move(options)))
		{
			active_port = port;
			return true;
		}

		StopServer();
		return false;
	}

	void StopServer()
	{
		if (!control)
			return;

		control->CloseAdmission();
		active_port = 0;
		server.Stop();
		backend->ShutdownWorkers();
		Host::RunOnCPUThread(
			[owner = std::move(control), target = std::move(backend)] {
				owner->Stop();
				target->Detach();
				DetachControl();
			},
			false);
	}
} // namespace Mcp
