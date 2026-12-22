#include "control/McpControl.h"
#include "tools/McpTools.h"
#include "server/McpServer.h"
#include "server/Typed.h"
#include <iostream>
#include <future>
#include <mutex>
#include <condition_variable>
#include <set>
#include <stdexcept>
using namespace Mcp;
void Check(bool ok, const char* message)
{
	if (!ok)
		throw std::runtime_error(message);
}
template <class T>
T Parse(std::string_view text)
{
	auto parsed = rfl::json::read<T, rfl::NoExtraFields>(text);
	if (!parsed)
		throw std::runtime_error(parsed.error().what());
	return std::move(*parsed);
}
struct Fake final : ControlBackend
{
	std::string state = "running", failure;
	std::map<unsigned, std::optional<InputState>> input;
	std::deque<std::function<void()>> queue;
	std::mutex queueMutex;
	std::condition_variable queueReady;
	unsigned step = 0;
	bool captureFailure = false;
	Done pending;
	VmStatus Status() override
	{
		return {state, {"test", "TEST", ""}, 1, false};
	}
	std::vector<ControllerInfo> Controllers() override
	{
		return {{0, true, "DualShock2", {{"Cross", true}, {"Circle", true}}, {"left_x", "left_y"}},
			{1, true, "DualShock2", {{"Cross", true}}, {}}};
	}
	std::vector<SaveSlotInfo> SaveStates() override
	{
		return {{1, "test.p2s", false}};
	}
	std::string CheckInput() override
	{
		return failure;
	}
	void ApplyInput(unsigned controller, const std::optional<InputState>& value) override
	{
		input[controller] = value;
	}
	void Enqueue(std::function<void()> callback) override
	{
		{
			std::lock_guard lock(queueMutex);
			queue.push_back(std::move(callback));
		}
		queueReady.notify_one();
	}
	void Drain()
	{
		for (;;)
		{
			std::function<void()> callback;
			{
				std::lock_guard lock(queueMutex);
				if (queue.empty())
					return;
				callback = std::move(queue.front());
				queue.pop_front();
			}
			callback();
		}
	}
	void DrainWhenQueued()
	{
		std::unique_lock lock(queueMutex);
		Check(
			queueReady.wait_for(lock, std::chrono::seconds(2), [&] { return !queue.empty(); }), "CPU callback queued");
		lock.unlock();
		Drain();
	}
	void Pause(bool paused) override
	{
		state = paused ? "paused" : "running";
	}
	void Step(unsigned frames) override
	{
		step = frames;
		state = "running";
	}
	void CancelStep() override
	{
		step = 0;
		state = "paused";
	}
	void Start(const BackendCommand& command, Done done) override
	{
		if (command.kind == BackendKind::Screenshot)
		{
			if (captureFailure)
			{
				done({}, "capture failed");
				return;
			}
			OperationResult result;
			result.image = "cG5n";
			result.width = 2;
			result.height = 2;
			done(std::move(result), {});
		}
		else
			pending = std::move(done);
	}
	void Frame(Control& control)
	{
		Check(state == "running", "cannot tick paused VM");
		if (step && --step == 0)
			state = "paused";
		control.FrameBoundary();
	}
};
OperationInfo Get(Control& control, const std::string& id)
{
	return control.GetOperation({id}).data;
}
int main()
{
	try
	{
		auto backend = std::make_shared<Fake>();
		auto control = std::make_shared<Control>(backend);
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
		RegisterAll(registry, control);
		Check(entries.size() == 18, "all tools registered");
		const std::set<std::string> expected{"get_status", "observe", "pause", "resume", "send_input", "step",
			"get_operation", "cancel_operation", "cancel_all_inputs", "boot", "reset", "stop", "change_disc",
			"eject_disc", "set_speed", "list_save_states", "save_state", "load_state"};
		for (const auto& [name, tool] : entries)
		{
			Check(expected.contains(name), "only intended tools exposed");
			Check(tool.schema.find("2020-12") != std::string::npos, "generated schema for every tool");
			Check(tool.invoke(R"({"__unknown":1})").isError, "unknown argument rejected for every tool");
		}
		Check(entries.at("step").invoke(R"({"frames":1,"inputs":[]})").isError, "step does not accept input");
		Check(entries.at("send_input").invoke(R"({"actions":[{"frames":1,"buttons":{"Cross":2}}]})").isError,
			"invalid pressure rejected");
		Check(control->ListSaveStates().slots.size() == 1, "save slots read immediately");
		auto send = [&](std::string_view value) {
			return control->SendInput(Parse<SendInputArgs>(value)).operation_ids.front();
		};
		const auto cross = send(R"({"actions":[{"frames":15,"buttons":{"Cross":1}}]})");
		backend->Frame(*control);
		for (int i = 0; i < 5; i++)
			backend->Frame(*control);
		const auto circle = send(R"({"actions":[{"frames":15,"buttons":{"Circle":1}}]})");
		backend->Frame(*control);
		Check(backend->input[0]->buttons.contains("Cross") && backend->input[0]->buttons.contains("Circle"), "overlap");
		for (int i = 0; i < 9; i++)
			backend->Frame(*control);
		Check(Get(*control, cross).state == "completed", "first hold ended");
		Check(backend->input[0]->buttons.contains("Circle") && !backend->input[0]->buttons.contains("Cross"),
			"second hold remains");
		control->CancelOperation({circle});
		Check(!backend->input[0], "input override released");
		const auto weak = send(R"({"actions":[{"frames":10,"buttons":{"Cross":0.3}}]})");
		const auto strong = send(R"({"actions":[{"frames":3,"buttons":{"Cross":0.8}}]})");
		backend->Frame(*control);
		Check(backend->input[0]->buttons.at("Cross") == 0.8, "maximum pressure");
		control->CancelOperation({strong});
		Check(backend->input[0]->buttons.at("Cross") == 0.3, "cancel only own pressure");
		const auto axis = send(R"({"actions":[{"frames":20,"sticks":{"left_x":-1}}]})");
		backend->Frame(*control);
		const auto center = send(R"({"actions":[{"frames":2,"sticks":{"left_x":0}}]})");
		backend->Frame(*control);
		Check(backend->input[0]->sticks.at("left_x") == 0, "explicit centering");
		backend->Frame(*control);
		backend->Frame(*control);
		Check(backend->input[0]->sticks.at("left_x") == -1, "previous axis restored");
		control->CancelOperation({axis});
		control->CancelOperation({weak});
		auto batch = control->SendInput(Parse<SendInputArgs>(
			R"({"actions":[{"frames":3,"buttons":{"Cross":1}},{"controller":1,"frames":3,"buttons":{"Cross":1}}]})"));
		backend->Frame(*control);
		Check(backend->input[0] && backend->input[1], "controllers independent");
		control->Invalidate("controller", false, 0);
		Check(!backend->input[0] && backend->input[1], "controller local invalidation");
		control->CancelAllInputs({});
		control->Pause();
		send(R"({"actions":[{"frames":15,"buttons":{"Cross":1}}]})");
		auto frame = control->StepFrames(Parse<StepArgs>(R"({"frames":5})")).operation_id;
		backend->Drain();
		Check(backend->input[0] && backend->input[0]->buttons.contains("Cross"), "input before first step frame");
		for (int i = 0; i < 5; i++)
			backend->Frame(*control);
		Check(Get(*control, frame).state == "completed" && backend->state == "paused", "five frame step");
		Check(control->GetOperation({frame}).png_base64.has_value(), "step always captures PNG");
		Check(Get(*control, frame).result->frame.has_value(), "step reports captured frame");
		auto status = control->GetStatus();
		Check(status.frame > 0 && !status.active_operations.empty(), "long hold survives step");
		auto next = control->StepFrames(Parse<StepArgs>(R"({"frames":10})")).operation_id;
		backend->Drain();
		for (int i = 0; i < 10; i++)
			backend->Frame(*control);
		Check(Get(*control, next).state == "completed" && !backend->input[0], "remaining hold completed");
		backend->captureFailure = true;
		auto failed = control->StepFrames(Parse<StepArgs>(R"({"frames":2})")).operation_id;
		backend->Drain();
		backend->Frame(*control);
		backend->Frame(*control);
		Check(Get(*control, failed).state == "failed" && *Get(*control, failed).completed_frames == 2,
			"capture error retains completed frame count");
		backend->captureFailure = false;
		auto delayed = Parse<SendInputArgs>(
			R"({"actions":[{"frames":1,"delay_frames":2,"buttons":{"Cross":1}}],"request_id":"retry"})");
		const auto first = control->SendInput(delayed).operation_ids.front();
		Check(control->SendInput(delayed).operation_ids.front() == first, "request id deduplicates");
		bool mismatch = false;
		try
		{
			control->SendInput(
				Parse<SendInputArgs>(R"({"actions":[{"frames":2,"buttons":{"Cross":1}}],"request_id":"retry"})"));
		}
		catch (...)
		{
			mismatch = true;
		}
		Check(mismatch, "request id collision rejected");
		control->Resume();
		backend->Frame(*control);
		Check(!backend->input[0], "delay first frame");
		backend->Frame(*control);
		Check(backend->input[0].has_value(), "delay starts on target");
		backend->Frame(*control);
		Check(!backend->input[0], "one frame hold ends");
		auto observing = std::async(std::launch::async, [&] { return control->Observe(); });
		backend->DrainWhenQueued();
		auto image = observing.get();
		Check(image.png_base64.has_value() && image.data.width == 2 && image.data.frame == control->GetStatus().frame,
			"observe returns current PNG directly");
		auto waiting = std::async(std::launch::async, [&] {
			try
			{
				control->Observe();
				return false;
			}
			catch (const Failure&)
			{
				return true;
			}
		});
		{
			std::unique_lock lock(backend->queueMutex);
			Check(backend->queueReady.wait_for(lock, std::chrono::seconds(2), [&] { return !backend->queue.empty(); }),
				"observe queued before shutdown");
		}
		control->CloseAdmission();
		Check(waiting.wait_for(std::chrono::seconds(1)) == std::future_status::ready, "shutdown releases observation");
		const bool stopped = waiting.get();
		Check(stopped, "observation reports shutdown");
		backend->Drain();
		control->Stop();
		Check(!backend->input[1], "stop releases overrides");
		std::cout << "Typed scheduler passed\n";
		return 0;
	}
	catch (const std::exception& e)
	{
		std::cerr << e.what() << '\n';
		return 1;
	}
}
