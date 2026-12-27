#include "service/handler_error_normalization.h"

#include "core/schema/runtime_schema_validator.h"

namespace xdebug_design {

namespace {

void patch_example_path(ErrorNormalizationJson& example,
                        const std::string& invalid_arg,
                        const ErrorNormalizationJson& value) {
    if (!example.is_object()) return;
    if (invalid_arg == "args.time_range.begin" ||
        invalid_arg == "args.time_range.end") {
        ErrorNormalizationJson& args = example["args"];
        if (!args.is_object()) args = ErrorNormalizationJson::object();
        args["time_range"] = {{"begin", "0ns"}, {"end", "100ns"}};
    } else if (invalid_arg == "args.channel") {
        example["args"]["channel"] = value;
    }
}

}  // namespace

void normalize_handler_error(const ErrorNormalizationJson& request,
                             ErrorNormalizationJson& error) {
    const std::string action =
        request.is_object() && request.contains("action") &&
                request["action"].is_string()
            ? request["action"].get<std::string>()
            : std::string();
    const std::string message =
        error.contains("message") && error["message"].is_string()
            ? error["message"].get<std::string>()
            : std::string();
    if (message.find("INVALID_REQUEST:") == 0)
        error["code"] = "INVALID_REQUEST";
    if (message.find("TIME_RANGE_INVALID:") == 0)
        error["code"] = "TIME_RANGE_INVALID";
    if (message.find("TIME_SPEC_INVALID:") == 0)
        error["code"] = "TIME_SPEC_INVALID";
    bool attach_syntax_example = false;
    std::string patch_path;
    ErrorNormalizationJson patch_value;
    const auto infer_parameter = [&](const std::string& invalid_arg,
                                     const std::string& expected) {
        if (error.contains("invalid_arg")) return;
        error["invalid_arg"] = invalid_arg;
        error["expected"] = expected;
    };
    if (message.find("end time is before begin time") != std::string::npos ||
        message.find("args.time_range.end is before args.time_range.begin") !=
            std::string::npos) {
        if (!error.contains("invalid_arg")) {
            infer_parameter(
                "args.time_range.end",
                "time_range.end must be greater than or equal to time_range.begin");
            patch_path = "args.time_range.end";
            attach_syntax_example = true;
        }
    } else if (message.find("Invalid time") != std::string::npos ||
               message.find("TIME_SPEC_INVALID") != std::string::npos) {
        std::string invalid = "args.time";
        const ErrorNormalizationJson args =
            request.is_object() && request.contains("args") &&
                    request["args"].is_object()
                ? request["args"]
                : ErrorNormalizationJson::object();
        if (args.contains("time_range") && args["time_range"].is_object()) {
            const ErrorNormalizationJson tr = args["time_range"];
            if (tr.contains("begin")) invalid = "args.time_range.begin";
            if (tr.contains("end") && message.find("end") != std::string::npos)
                invalid = "args.time_range.end";
        }
        if (!error.contains("invalid_arg")) {
            infer_parameter(invalid,
                            "time string such as 10ns, 100ps, or max for end");
            patch_path = invalid;
            attach_syntax_example = true;
        }
    } else if (message.find("Clock signal not found") != std::string::npos) {
        infer_parameter("args.clock", "existing clock signal path");
    } else if (message.find("Signal not found") != std::string::npos ||
               message.find("signal not found") != std::string::npos) {
        infer_parameter("args.signal", "existing signal path");
    } else if (message.find("AXI config not found") != std::string::npos ||
               message.find("APB config not found") != std::string::npos ||
               message.find("AHB config not found") != std::string::npos ||
               message.find("CONFIG_NOT_FOUND") != std::string::npos) {
        infer_parameter("args.name",
                        "name of a previously loaded config");
    }
    const ErrorNormalizationJson args =
        request.is_object() && request.contains("args") &&
                request["args"].is_object()
            ? request["args"]
            : ErrorNormalizationJson::object();
    if (action == "axi.channel_stall" && args.contains("channel") &&
        args["channel"].is_string()) {
        const std::string channel = args["channel"].get<std::string>();
        if (channel != "aw" && channel != "w" && channel != "b" &&
            channel != "ar" && channel != "r") {
            error["invalid_arg"] = "args.channel";
            error["expected"] = "one of aw, w, b, ar, r";
            error["available_values"] =
                ErrorNormalizationJson::array({"aw", "w", "b", "ar", "r"});
            patch_path = "args.channel";
            patch_value = "ar";
            attach_syntax_example = true;
        }
    }
    const std::string code =
        error.contains("code") && error["code"].is_string()
            ? error["code"].get<std::string>()
            : std::string();
    if (!attach_syntax_example) {
        attach_syntax_example =
            code == "INVALID_REQUEST" ||
            code == "TIME_RANGE_INVALID" ||
            code == "TIME_SPEC_INVALID" ||
            code == "INVALID_ENUM" ||
            code == "INVALID_ARGUMENT" ||
            code == "MISSING_FIELD";
    }
    if (attach_syntax_example &&
        error.contains("invalid_arg") &&
        !error.contains("correct_example")) {
        ErrorNormalizationJson example =
            xdebug_core::valid_request_example(action);
        if (!patch_path.empty()) {
            patch_example_path(example, patch_path, patch_value);
        }
        if (!example.is_null()) {
            error["correct_example"] = example;
        }
    }
}

}  // namespace xdebug_design
