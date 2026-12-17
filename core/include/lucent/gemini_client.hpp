#pragma once

#include "lucent/types.hpp"

#include <string>

namespace lucent {

// Pure C++20 JSON payload builders, config token parser, and response parsers for:
//  - Gemini Decisions API (v1beta, model: gemini-decision-2, zero output tokens)
//  - Gemini 4 Hydrogen (model: gemini-4-hydrogen, multimodal reasoning for appeals & repeat exits)
class GeminiClient {
public:
    static std::string decisions_endpoint();
    static std::string decisions_model();
    static std::string hydrogen_endpoint();
    static std::string hydrogen_model();

    // Extracts Gemini API token from a local config file (INI/key=value or simple JSON)
    static std::string parse_api_key_from_config(const std::string& config_contents);

    static std::string build_guard_decision_request(
        const std::string& task_title,
        const std::string& definition_of_done,
        const std::string& url_or_app,
        const std::string& window_title);

    static std::string build_verification_decision_request(
        const std::string& task_title,
        const std::string& definition_of_done,
        const std::string& evidence_summary,
        const std::string& base64_screenshot_png = "");

    static std::string build_hydrogen_appeal_request(
        const std::string& task_title,
        const std::string& definition_of_done,
        const std::string& user_rebuttal,
        float prior_confidence,
        const std::string& base64_screenshot_png = "");

    static std::string build_hydrogen_exit_request(
        const std::string& task_title,
        const std::string& justification,
        const std::vector<EmergencyExitRecord>& prior_exits);

    // Returns true if the JSON body looks like a valid Decisions API payload (not an error object)
    static bool is_valid_decision_response(const std::string& json_body);

    // Parses gemini-decision-2 structured probability & spread-aware confidence responses
    static GuardEntry parse_guard_decision_response(
        const std::string& context_cluster,
        const std::string& target,
        const std::string& json_body);

    static VerificationResult parse_verification_response(
        const std::string& json_body,
        bool is_hydrogen_appeal);

    // Extracts the generated text reflection from a Gemini 4 Hydrogen generateContent response
    static std::string parse_hydrogen_text(const std::string& json_body);

    static std::string json_escape(const std::string& s);
};

} // namespace lucent
