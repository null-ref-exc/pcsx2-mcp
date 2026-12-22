#include "McpHttpServer.h"
#include "McpFailure.h"
#include <mcp_server.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <thread>

namespace Mcp
{
	namespace
	{
		class Executor
		{
			struct Job
			{
				std::mutex mutex;
				std::condition_variable ready;
				ToolResult result;
				bool finished = false;
				bool started = false;
				std::chrono::steady_clock::time_point deadline;

				void Cancel(const char* reason)
				{
					std::lock_guard lock(mutex);

					if (finished)
					{
						return;
					}

					result = ToolError(started ? std::string(reason) + "; execution already started and is not rolled back" : reason);
					finished = true;
					ready.notify_all();
				}
			};

		public:
			explicit Executor(CpuDispatcher dispatch)
				: m_dispatch(std::move(dispatch))
			{
				for (unsigned i = 0; i < 4; i++)
				{
					m_workers.emplace_back([this] { Worker(); });
				}
			}

			~Executor()
			{
				Stop();
				for (auto& worker : m_workers)
				{
					if (worker.joinable())
					{
						worker.join();
					}
				}
			}

			ToolResult Call(std::function<ToolResult(std::string_view)> handler, ToolOptions options, std::string input)
			{
				auto job = std::make_shared<Job>();
				job->deadline = std::chrono::steady_clock::now() + options.timeout;

				{
					std::lock_guard lock(m_mutex);

					if (m_stopping)
					{
						return ToolError("Server is stopping");
					}

					std::erase_if(m_jobs, [](const auto& value) { return value.expired(); });
					m_jobs.push_back(job);
				}

				auto invoke = [job, handler = std::move(handler), input = std::move(input)] {
					{
						std::lock_guard lock(job->mutex);

						if (job->finished)
						{
							return;
						}

						if (std::chrono::steady_clock::now() >= job->deadline)
						{
							job->result = ToolError("Tool timed out before execution");
							job->finished = true;
							job->ready.notify_all();

							return;
						}

						job->started = true;
					}

					ToolResult reply;

					try
					{
						reply = handler(input);
					}
					catch (const std::exception& e)
					{
						reply = ToolError(e.what());
					}
					catch (...)
					{
						reply = ToolError("Unhandled tool exception");
					}

					{
						std::lock_guard lock(job->mutex);

						if (!job->finished)
						{
							job->result =
								std::chrono::steady_clock::now() >= job->deadline ?
									ToolError("Tool timed out; execution already started and is not rolled back") :
									std::move(reply);
							job->finished = true;
						}
					}

					job->ready.notify_all();
				};

				try
				{
					if (options.execution == ExecutionThread::CpuThread)
					{
						if (!m_dispatch)
						{
							job->Cancel("CPU dispatcher unavailable");
						}
						else
						{
							m_dispatch(std::move(invoke));
						}
					}
					else
					{
						std::lock_guard lock(m_mutex);
						if (!m_stopping)
						{
							m_work.push_back(std::move(invoke));
							m_workReady.notify_one();
						}
					}
				}
				catch (const std::exception& e)
				{
					job->Cancel(e.what());
				}
				catch (...)
				{
					job->Cancel("Dispatcher failed");
				}

				std::unique_lock lock(job->mutex);
				if (!job->ready.wait_until(lock, job->deadline, [&] { return job->finished; }))
				{
					lock.unlock();
					job->Cancel("Tool timed out");
					lock.lock();
				}

				return job->result;
			}

			void Stop()
			{
				std::lock_guard lock(m_mutex);
				m_stopping = true;

				for (const auto& weak : m_jobs)
				{
					if (auto job = weak.lock())
					{
						job->Cancel("Server is stopping");
					}
				}

				m_jobs.clear();
				m_work.clear();
				m_workReady.notify_all();
			}

		private:
			void Worker()
			{
				for (;;)
				{
					std::function<void()> work;

					{
						std::unique_lock lock(m_mutex);
						m_workReady.wait(lock, [&] { return m_stopping || !m_work.empty(); });

						if (m_stopping)
						{
							return;
						}

						work = std::move(m_work.front());
						m_work.pop_front();
					}

					work();
				}
			}

			CpuDispatcher m_dispatch;
			std::mutex m_mutex;
			std::condition_variable m_workReady;
			std::vector<std::weak_ptr<Job>> m_jobs;
			std::deque<std::function<void()>> m_work;
			bool m_stopping = false;
			std::vector<std::thread> m_workers;
		};

	} // namespace

	struct HttpServer::State
	{
		std::mutex mutex;
		std::unique_ptr<mcp::server> runtime;
		std::shared_ptr<Executor> executor;
		unsigned short port = 0;
		void Stop()
		{
			if (executor)
			{
				executor->Stop();
			}

			if (runtime)
			{
				runtime->stop();
				runtime.reset();
			}

			executor.reset();
			port = 0;
		}
		~State()
		{
			Stop();
		}
	};

	HttpServer::HttpServer()
		: m_state(std::make_unique<State>())
	{
	}

	HttpServer::~HttpServer() = default;

	bool HttpServer::Start(unsigned short port, ServerOptions options)
	{
		auto& state = *m_state;
		std::lock_guard lock(state.mutex);

		if (state.runtime)
		{
			return state.port == port;
		}

		if (!port)
		{
			return false;
		}

		try
		{
			state.executor = std::make_shared<Executor>(std::move(options.dispatchCpu));
			
			mcp::server::configuration config;
			config.host = "127.0.0.1";
			config.port = port;
			config.mcp_endpoint = "/mcp";
			config.max_sessions = 10;
			config.session_timeout = 0;

			state.runtime = std::make_unique<mcp::server>(config);
			state.runtime->set_server_info("pcsx2", "1.0");
			state.runtime->set_capabilities(mcp::json{{"tools", {{"listChanged", false}}}});

			ToolRegistrar registrar([&](std::string name, std::string description, std::string schemaText,
										ToolOptions toolOptions, std::function<ToolResult(std::string_view)> invoke) {
				mcp::tool descriptor;
				descriptor.name = name;
				descriptor.description = std::move(description);
				
				auto schema = mcp::json::parse(schemaText);
				if (schema.contains("$ref") && schema.contains("$defs"))
				{
					const auto ref = schema.at("$ref").get<std::string>();
					if (ref.rfind("#/$defs/", 0) != 0)
					{
						throw Failure("Invalid tool schema: " + name);
					}

					auto root = schema.at(mcp::json::json_pointer(ref.substr(1)));
					if (!root.is_object() || root.value("type", "") != "object")
					{
						throw Failure("Tool schema must describe an object: " + name);
					}

					root["$schema"] = schema.at("$schema");
					root["$defs"] = schema.at("$defs");
					schema = std::move(root);
				}

				if (!schema.is_object() || schema.value("type", "") != "object")
				{
					throw Failure("Tool schema must describe an object: " + name);
				}

				descriptor.parameters_schema = std::move(schema);
				descriptor.annotations = mcp::json{{"readOnlyHint", toolOptions.readOnly},
					{"destructiveHint", toolOptions.destructive}, {"openWorldHint", false}};

				state.runtime->register_tool(descriptor,
					[executor = state.executor, invoke = std::move(invoke), toolOptions](
						const mcp::json& args, const std::string&) -> mcp::json {
						const auto reply = executor->Call(invoke, toolOptions, args.dump());

						if (reply.isError)
						{
							throw Failure(reply.text);
						}

						mcp::json content = mcp::json::array({{{"type", "text"}, {"text", reply.text}}});

						if (reply.png_base64)
						{
							content.push_back(
								{{"type", "image"}, {"data", *reply.png_base64}, {"mimeType", "image/png"}});
						}

						return content;
					});
			});

			if (options.registerTools)
			{
				options.registerTools(registrar);
			}

			if (!state.runtime->start(false))
			{
				throw Failure("Cannot start MCP server");
			}

			state.port = port;
			return true;
		}
		catch (...)
		{
			state.Stop();
			return false;
		}
	}
	void HttpServer::Stop()
	{
		std::lock_guard lock(m_state->mutex);
		m_state->Stop();
	}
} // namespace Mcp
