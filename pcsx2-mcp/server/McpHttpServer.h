#pragma once
#include "Typed.h"
#include <functional>
#include <memory>
namespace Mcp
{
	using CpuDispatcher = std::function<void(std::function<void()>)>;
	struct ServerOptions
	{
		CpuDispatcher dispatchCpu;
		std::function<void(ToolRegistrar&)> registerTools;
	};
	class HttpServer
	{
	public:
		HttpServer();
		~HttpServer();
		HttpServer(const HttpServer&) = delete;
		HttpServer& operator=(const HttpServer&) = delete;
		bool Start(unsigned short port, ServerOptions options);
		void Stop();

	private:
		struct State;
		std::unique_ptr<State> m_state;
	};
} // namespace Mcp
