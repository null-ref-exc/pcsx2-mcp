#pragma once
#include "control/McpControl.h"
#include "server/McpServer.h"
namespace Mcp
{
	std::shared_ptr<ControlBackend> CreateEmulatorBackend(Frontend frontend);
	void AttachControl(const std::shared_ptr<Control>& control, const std::shared_ptr<ControlBackend>& backend);
	void DetachControl();
} // namespace Mcp
