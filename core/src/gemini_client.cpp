#include "lucent/gemini_client.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace lucent {

namespace {

using text::to_lower_ascii;
using text::trim_ascii;

std::string strip_quotes(std::string s) {
    s = trim_ascii(s);
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

bool extract_json_object(const std::string& json, const std::string& key, std::string& out_obj) {
    auto obj = text::json_object(json, key);
    if (!obj) return false;
    out_obj = std::move(*obj);
    return true;
}

// Top-level field of `obj` only, so nested sub-objects like "probabilities" are ignored.
bool extract_top_level_number(const std::string& obj, const std::string& key, float& out_val) {
    const auto v = text::json_number(obj, key, /*top_level_only=*/true);
    if (!v) return false;
    out_val = static_cast<float>(*v);
    return true;
}

bool extract_top_level_string(const std::string& obj, const std::string& key, std::string& out_val) {
    auto v = text::json_string(obj, key, /*top_level_only=*/true);
    if (!v) return false;
    out_val = std::move(*v);
    return true;
}

bool extract_any_string_field(const std::string& json, const std::string& key, std::string& out_val) {
    auto v = text::json_string(json, key);
    if (!v) return false;
    out_val = std::move(*v);
    return true;
}

bool is_known_token_key(const std::string& lower_key) {
    return lower_key == "gemini_api_key" ||
           lower_key == "api_key" ||
           lower_key == "gemini_token" ||
           lower_key == "token";
}

} // namespace

std::string GeminiClient::decisions_endpoint() {
    return "https://generativelanguage.googleapis.com/v1beta/decisions";
}

std::string GeminiClient::decisions_model() {
    return "gemini-decision-2";
}

std::string GeminiClient::helium_endpoint() {
    return "https://generativelanguage.googleapis.com/v1beta/models/gemini-helium:generateContent";
}

std::string GeminiClient::helium_model() {
    return "gemini-helium";
}

std::string GeminiClient::parse_api_key_from_config(const std::string& config_contents) {
    std::string text = config_contents;
    // Strip UTF-8 BOM if present
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }

    // 1. If the file looks like JSON, check known keys directly
    const std::string trimmed_all = trim_ascii(text);
    if (!trimmed_all.empty() && trimmed_all.front() == '{') {
        for (const char* k : {"gemini_api_key", "GEMINI_API_KEY", "api_key", "gemini_token", "token"}) {
            std::string val;
            if (extract_any_string_field(trimmed_all, k, val)) {
                val = trim_ascii(val);
                if (!val.empty()) return val;
            }
        }
        return {};
    }

    // 2. Otherwise parse line-oriented key=value / key: value (INI / dotenv style)
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_ascii(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' ||
            (line.size() >= 2 && line[0] == '/' && line[1] == '/')) {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            continue; // INI section header such as [gemini]
        }
        const size_t sep = line.find_first_of("=:");
        if (sep == std::string::npos) continue;

        const std::string key = to_lower_ascii(strip_quotes(line.substr(0, sep)));
        if (!is_known_token_key(key)) continue;

        std::string val = trim_ascii(line.substr(sep + 1));
        // Strip trailing inline comments when unquoted
        if (!val.empty() && val.front() != '"' && val.front() != '\'') {
            const size_t hash_pos = val.find(" #");
            if (hash_pos != std::string::npos) {
                val = trim_ascii(val.substr(0, hash_pos));
            }
        }
        if (!val.empty() && val.back() == ',') {
            val.pop_back();
            val = trim_ascii(val);
        }
        val = strip_quotes(std::move(val));
        if (!val.empty()) {
            return val;
        }
    }
    return {};
}

std::string GeminiClient::json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20) {
                char buf[8]{};
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    return out;
}

std::string GeminiClient::build_guard_decision_request(
    const std::string& task_title,
    const std::string& description,
    const std::string& step,
    const std::string& url_or_app,
    const std::string& window_title) {
    std::ostringstream oss;
    oss << "{"
        << "\"model\":\"" << decisions_model() << "\","
        << "\"input\":\"Active task: " << json_escape(task_title)
        << (description.empty() ? "" : "\\nTask description: ") << json_escape(description)
        << (step.empty() ? "" : "\\nCurrent step: ") << json_escape(step)
        << "\\nApp/URL: " << json_escape(url_or_app)
        << "\\nTitle: " << json_escape(window_title) << "\","
        << "\"questions\":{"
        << "\"is_relevant\":{"
        << "\"type\":\"noul\","
        << "\"instructions\":\"Does this page or app support the active task? Judge the page's own topic from its title and URL, not the site it is on.\","
        << "\"criteria\":{"
        << "\"true_description\":\"On the task's subject or a tool for doing it: articles, lectures, videos, documentation, or references about the topic, on any site (e.g. a Wikipedia article or YouTube lecture on the subject).\","
        << "\"false_description\":\"Unrelated to the task's subject: entertainment, games, social media, shopping, news, or off-topic pages, even on educational or video sites.\""
        << "}"
        << "},"
        << "\"activity_class\":{"
        << "\"type\":\"choice\","
        << "\"instructions\":\"Classify this activity relative to the active task.\","
        << "\"criteria\":{"
        << "\"deep_work\":\"Core production or focused execution on the active task.\","
        << "\"study_research\":\"Documentation, tutorials, references, or study supporting the task.\","
        << "\"admin_comms\":\"Email, calendar, messages, or administrative coordination.\","
        << "\"neutral_tool\":\"General system utility, file manager, or neutral reference tool.\","
        << "\"distraction\":\"Entertainment, social feeds, gaming, or off-task browsing.\""
        << "}"
        << "},"
        << "\"distraction_risk\":{"
        << "\"type\":\"score\","
        << "\"instructions\":\"Rate distraction severity relative to the active task.\","
        << "\"criteria\":["
        << "\"Helpful: directly advances the active task.\","
        << "\"Mostly relevant: supporting reference or utility.\","
        << "\"Mixed: borderline or tangential to the task.\","
        << "\"Distracting: pulls attention away from the task.\","
        << "\"Severe distraction: purely off-task entertainment or mindless drift.\""
        << "]"
        << "}"
        << "}}";
    return oss.str();
}

std::string GeminiClient::build_verification_decision_request(
    const std::string& task_title,
    const std::string& definition_of_done,
    const std::string& evidence_summary,
    const std::string& base64_screenshot_png) {
    std::ostringstream oss;
    oss << "{"
        << "\"model\":\"" << decisions_model() << "\","
        << "\"input\":["
        << "{\"type\":\"text\",\"text\":\"Task: " << json_escape(task_title)
        << "\\nDefinition of Done: " << json_escape(definition_of_done)
        << "\\nEvidence note: " << json_escape(evidence_summary) << "\"}";
    if (!base64_screenshot_png.empty()) {
        oss << ",{\"type\":\"image\",\"mime_type\":\"image/png\",\"data\":\"" << base64_screenshot_png << "\"}";
    }
    oss << "],"
        << "\"questions\":{"
        << "\"dod_satisfied\":{"
        << "\"type\":\"noul\","
        << "\"instructions\":\"Does the evidence show meaningful progress or completion of the Definition of Done?\""
        << "},"
        << "\"effort_grade\":{"
        << "\"type\":\"score\","
        << "\"instructions\":\"Rate verifiable effort shown in the evidence.\","
        << "\"criteria\":["
        << "\"Minimal or no verifiable effort.\","
        << "\"Initial setup or small partial start.\","
        << "\"Moderate verifiable progress.\","
        << "\"Strong concrete progress toward Definition of Done.\","
        << "\"Complete, thorough fulfillment of Definition of Done.\""
        << "]"
        << "},"
        << "\"evidence_sufficient\":{"
        << "\"type\":\"noul\","
        << "\"instructions\":\"Is the supplied evidence clear enough to judge fairly?\""
        << "}"
        << "}}";
    return oss.str();
}

// Tier 4 runs with Google Search grounding so it can judge pages and topics newer than its
// training data, and with medium thinking for a more careful verdict.
static constexpr const char* kHeliumConfig =
    "\"tools\":[{\"google_search\":{}}],"
    "\"generationConfig\":{\"thinkingConfig\":{\"thinkingLevel\":\"medium\"}}";

std::string GeminiClient::build_helium_appeal_request(
    const std::string& task_title,
    const std::string& description,
    const std::string& step,
    const std::string& user_rebuttal,
    float prior_confidence,
    bool ask_always,
    const std::string& base64_screenshot_png) {
    char conf_buf[16]{};
    std::snprintf(conf_buf, sizeof(conf_buf), "%.2f", prior_confidence);

    std::ostringstream oss;
    oss << "{"
        << "\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\""
        << "You are Lucent's fair appeal arbiter. Base decider (" << decisions_model() << ") scored "
        << conf_buf << " on Task: " << json_escape(task_title)
        << (description.empty() ? "" : ". Task description: ") << json_escape(description)
        << (step.empty() ? "" : ". Current step: ") << json_escape(step) << ". "
        << "User rebuttal: " << json_escape(user_rebuttal)
        << (task_title == "general" ? " No focus block is running: a daily limit the user set blocks it, and ONCE lasts until the limit starts over tomorrow, ALWAYS for good."
                                    : " ONCE lasts until this block ends. ALWAYS lasts for this task whenever it runs again.")
        << (ask_always ? " The user asks for ALWAYS. Grant it only if the task needs this again and again. If it is needed now but not as a rule, such as a chat app for one voice call, grant ONCE."
                         " Reply concisely with VERDICT: ALWAYS, VERDICT: ONCE or VERDICT: FAIL followed by a 1-sentence reason, addressed to the user.\"}"
                       : " The user asks for ONCE."
                         " Reply concisely with VERDICT: ONCE or VERDICT: FAIL followed by a 1-sentence reason, addressed to the user.\"}");
    if (!base64_screenshot_png.empty()) {
        oss << ",{\"inline_data\":{\"mime_type\":\"image/png\",\"data\":\"" << base64_screenshot_png << "\"}}";
    }
    oss << "]}]," << kHeliumConfig << "}";
    return oss.str();
}

std::string GeminiClient::build_helium_exit_request(
    const std::string& task_title,
    const std::string& justification,
    const std::vector<EmergencyExitRecord>& prior_exits) {
    std::ostringstream hist;
    for (const auto& ex : prior_exits) {
        hist << "- " << ex.timestamp << " (" << ex.task_title << "): " << ex.justification << "\n";
    }
    std::ostringstream oss;
    oss << "{"
        << "\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\""
        << "User requested Emergency Exit from: " << json_escape(task_title)
        << ". Current reason: " << json_escape(justification)
        << ". Prior exits:\\n" << json_escape(hist.str())
        << "Give a calm, supportive 1-sentence accountability reflection.\"}]}],"
        << kHeliumConfig << "}";
    return oss.str();
}

bool GeminiClient::is_valid_decision_response(const std::string& json_body) {
    std::string answers_obj;
    if (!extract_json_object(json_body, "answers", answers_obj)) {
        return false;
    }
    std::string q_obj;
    return extract_json_object(answers_obj, "is_relevant", q_obj) ||
           extract_json_object(answers_obj, "dod_satisfied", q_obj);
}

GuardEntry GeminiClient::parse_guard_decision_response(
    const std::string& context_cluster,
    const std::string& target,
    const std::string& json_body) {
    GuardEntry e{};
    e.context_cluster = context_cluster;
    e.target = target;
    e.source = "decision-2";

    std::string answers_scope = json_body;
    std::string answers_obj;
    if (extract_json_object(json_body, "answers", answers_obj)) {
        answers_scope = std::move(answers_obj);
    }

    // 1. Parse `is_relevant` (noul: full [0.0, 1.0] range in gemini-decision-2)
    float rel = 0.5f;
    float rel_conf = -1.0f;
    std::string rel_obj;
    if (extract_json_object(answers_scope, "is_relevant", rel_obj)) {
        float noul_val = 0.5f;
        if (extract_top_level_number(rel_obj, "noul", noul_val)) {
            rel = std::clamp(noul_val, 0.0f, 1.0f);
        }
        float conf_val = -1.0f;
        if (extract_top_level_number(rel_obj, "confidence", conf_val)) {
            rel_conf = std::clamp(conf_val, 0.0f, 1.0f);
        }
    }

    e.verdict = (rel >= 0.5f) ? GuardVerdict::Allow : GuardVerdict::Block;
    const float prob_certainty = (rel >= 0.5f) ? rel : (1.0f - rel);
    e.confidence = (rel_conf >= 0.0f) ? rel_conf : prob_certainty;

    // 2. Parse `activity_class` choice label directly
    std::string cls_obj;
    std::string chosen;
    if (extract_json_object(answers_scope, "activity_class", cls_obj) &&
        extract_top_level_string(cls_obj, "choice", chosen) && !chosen.empty()) {
        e.category = chosen;
    } else {
        e.category = (rel >= 0.5f) ? "study_research" : "distraction";
    }

    // 3. Parse `distraction_risk` rubric score & Decision-2 spread-aware confidence
    std::string risk_obj;
    if (extract_json_object(answers_scope, "distraction_risk", risk_obj)) {
        float risk_score = -1.0f;
        float risk_conf = -1.0f;
        const bool has_score = extract_top_level_number(risk_obj, "score", risk_score);
        const bool has_conf = extract_top_level_number(risk_obj, "confidence", risk_conf);
        if (has_conf) {
            risk_conf = std::clamp(risk_conf, 0.0f, 1.0f);
            // If `is_relevant` and `distraction_risk` disagree or rubric spread is wide,
            // lower confidence so the result counts as uncertain (blocked; the user can appeal to Tier 4).
            const bool disagrees = has_score &&
                ((e.verdict == GuardVerdict::Allow && risk_score >= 2.5f) ||
                 (e.verdict == GuardVerdict::Block && risk_score <= 1.5f));
            if (disagrees) {
                e.confidence = std::min(e.confidence, 0.55f);
            } else if (prob_certainty < 0.85f) {
                e.confidence = std::min(e.confidence, risk_conf);
            }
        }
    }

    return e;
}

std::string GeminiClient::parse_helium_text(const std::string& json_body) {
    // A grounded reply can split its answer over several parts of the first candidate's
    // "parts" array, so join every "text" in that array. Later "text" keys (for example
    // groundingSupports segments) sit outside it and are ignored.
    std::string text;
    const size_t arr = text::json_value_start(json_body, "parts");
    if (arr != std::string::npos && json_body[arr] == '[') {
        size_t end = std::string::npos;
        int depth = 0;
        for (size_t i = arr; i < json_body.size(); ++i) {
            const char c = json_body[i];
            if (c == '"') {
                i = text::json_string_end(json_body, i);
                if (i == std::string::npos) break;
            } else if (c == '[' || c == '{') {
                ++depth;
            } else if (c == ']' || c == '}') {
                --depth;
                if (depth == 0) {
                    end = i;
                    break;
                }
            }
        }
        if (end != std::string::npos) {
            std::string_view rest(json_body.data() + arr, end - arr + 1);
            for (;;) {
                const size_t v = text::json_value_start(rest, "text");
                if (v == std::string::npos || rest[v] != '"') break;
                const size_t close = text::json_string_end(rest, v);
                if (close == std::string::npos) break;
                text += text::json_unescape(rest.substr(v + 1, close - v - 1));
                rest.remove_prefix(close + 1);
            }
        }
    }
    if (text.empty() && !extract_any_string_field(json_body, "text", text)) return {};
    // Collapse newlines into single spaces for clean 1-line UI presentation
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return trim_ascii(text);
}

VerificationResult GeminiClient::parse_verification_response(const std::string& json_body, bool is_helium_appeal) {
    VerificationResult r{};
    r.appealed = is_helium_appeal;
    if (is_helium_appeal) {
        r.model = helium_model();
        const std::string text = parse_helium_text(json_body);
        const std::string& eval_str = text.empty() ? json_body : text;

        // The word after "VERDICT:", which may stand in bold
        std::string word;
        if (size_t v = eval_str.find("VERDICT:"); v != std::string::npos) {
            for (v += 8; v < eval_str.size() && !std::isalpha(static_cast<unsigned char>(eval_str[v])); ++v) {}
            for (; v < eval_str.size() && std::isalpha(static_cast<unsigned char>(eval_str[v])); ++v) word += eval_str[v];
        }
        bool pass = false;
        if (word == "ALWAYS" || word == "ONCE" || word == "PASS") {
            pass = true;
            r.always = word == "ALWAYS";
        } else if (word == "FAIL") {
            pass = false;
        } else {
            pass = (eval_str.find("PASS") != std::string::npos ||
                    eval_str.find("Verified") != std::string::npos) &&
                   eval_str.find("FAIL") == std::string::npos;
        }

        r.passed = pass;
        r.dod_probability = pass ? 0.94f : 0.30f;
        r.effort_score = pass ? 4 : 2;
        r.points_awarded = pass ? 95 : 25;
        r.unlock_minutes_awarded = pass ? 15 : 0;
        // The verdict is for us; the reason after it is for the user
        std::string reason = text;
        if (const size_t v = reason.find("VERDICT:"); v != std::string::npos) {
            size_t end = v + 8;
            while (end < reason.size() && !std::isalpha(static_cast<unsigned char>(reason[end]))) ++end;
            while (end < reason.size() && std::isalpha(static_cast<unsigned char>(reason[end]))) ++end;
            reason.erase(v, end - v);
        }
        const size_t first = reason.find_first_not_of(" \t\r\n*_.:-");
        reason.erase(0, std::min(first, reason.size()));
        r.reasoning = !reason.empty()
            ? reason
            : (pass ? "Approved on appeal." : "Appeal declined.");
    } else {
        r.model = decisions_model();
        std::string answers_scope = json_body;
        std::string answers_obj;
        if (extract_json_object(json_body, "answers", answers_obj)) {
            answers_scope = std::move(answers_obj);
        }

        float p = 0.44f;
        std::string dod_obj;
        if (extract_json_object(answers_scope, "dod_satisfied", dod_obj)) {
            float noul_val = 0.44f;
            if (extract_top_level_number(dod_obj, "noul", noul_val)) {
                p = std::clamp(noul_val, 0.0f, 1.0f);
            }
        }

        int effort = std::clamp(static_cast<int>(p * 5.0f + 0.5f), 1, 5);
        std::string effort_obj;
        if (extract_json_object(answers_scope, "effort_grade", effort_obj)) {
            float score_val = -1.0f;
            if (extract_top_level_number(effort_obj, "score", score_val)) {
                // Rubric criteria has 5 levels indexed 0..4 -> effort score 1..5
                effort = std::clamp(static_cast<int>(std::round(score_val)) + 1, 1, 5);
            }
        }

        r.dod_probability = p;
        r.passed = p >= 0.65f;
        r.effort_score = effort;
        r.points_awarded = r.passed ? 95 : 0;
        r.unlock_minutes_awarded = r.passed ? 15 : 0;
        r.reasoning = r.passed
            ? "Verified."
            : "Low confidence. Appeal if this is needed for the block.";
    }
    return r;
}

} // namespace lucent
