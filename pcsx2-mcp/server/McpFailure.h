#pragma once
#include <exception>
#include <string>
#include <utility>

namespace Mcp
{
	class Failure final : public std::exception
	{
	public:
		explicit Failure(std::string message);
		const char* what() const noexcept override;

	private:
		std::string m_message;
	};
} // namespace Mcp
