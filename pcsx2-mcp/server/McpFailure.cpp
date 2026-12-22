#include "McpFailure.h"

namespace Mcp
{
	Failure::Failure(std::string message)
		: m_message(std::move(message))
	{
	}

	const char* Failure::what() const noexcept
	{
		return m_message.c_str();
	}
} // namespace Mcp
