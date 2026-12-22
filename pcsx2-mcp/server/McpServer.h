#pragma once
#include <functional>
#include <memory>
#include <string>
namespace Mcp
{
	class Control;
	class ToolRegistrar;
	void RegisterAll(ToolRegistrar& registrar, const std::shared_ptr<Control>& control);

	struct Frontend
	{
		std::function<void(const std::string&, bool, std::function<void(std::string)>)> boot;
		std::function<void(bool)> stop;
	};

	bool StartServer(unsigned short port = 8080, Frontend frontend = {});
	void StopServer();
} // namespace Mcp
