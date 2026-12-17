#include "lucent/gemini_client.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace lucent {

namespace {

std::string trim_ascii(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string strip_quotes(std::string s) {
    s = trim_ascii(std::move(s));
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

size_t find_json_string_end(const std::string& json, size_t open_quote) {
    bool escaped = false;
    for (size_t i = open_quote + 1; i < json.size(); ++i) {
        if (escaped) {
            escaped = false;
            continue;
        }
        if (json[i] == '\\') {
            escaped = true;
        } else if (json[i] == '"') {
            return i;
        }
    }
    return std::string::npos;
}

std::string unescape_json_string(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char n = raw[++i];
            switch (n) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u':
                if (i + 4 < raw.size()) {
                    unsigned int code = 0;
                    bool hex_ok = true;
                    for (size_t k = 1; k <= 4; ++k) {
                        const char hc = raw[i + k];
                        code <<= 4;
                        if (hc >= '0' && hc <= '9') code |= static_cast<unsigned int>(hc - '0');
                        else if (hc >= 'a' && hc <= 'f') code |= static_cast<unsigned int>(10 + hc - 'a');
                        else if (hc >= 'A' && hc <= 'F') code |= static_cast<unsigned int>(10 + hc - 'A');
                        else { hex_ok = false; break; }
                    }
                    if (hex_ok && code >= 0x20 && code <= 0x7E) {
                        out.push_back(static_cast<char>(code));
                    }
                    i += 4;
                }
                break;
            default:
                out.push_back(n);
                break;
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

// Finds the value start index immediately after `"key" :` (skipping quoted string contents).
size_t find_json_value_start(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    size_t i = 0;
    while (i < json.size()) {
        if (json[i] == '"') {
            const size_t end = find_json_string_end(json, i);
            if (end == std::string::npos) break;
            const bool match = (end - i + 1 == needle.size() &&
                                json.compare(i, needle.size(), needle) == 0);
            size_t j = end + 1;
            while (j < json.size() && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
            if (match && j < json.size() && json[j] == ':') {
                ++j;
                while (j < json.size() && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
                return j;
            }
            i = end + 1;
        } else {
            ++i;
        }
    }
    return std::string::npos;
}

// Extracts the balanced `{ ... }` JSON object assigned to `"key"`.
bool extract_json_object(const std::string& json, const std::string& key, std::string& out_obj) {
    const size_t start = find_json_value_start(json, key);
    if (start == std::string::npos || start >= json.size() || json[start] != '{') return false;
    int depth = 0;
    for (size_t i = start; i < json.size(); ++i) {
        if (json[i] == '"') {
            const size_t end = find_json_string_end(json, i);
            if (end == std::string::npos) return false;
            i = end;
            continue;
        }
        if (json[i] == '{') {
            ++depth;
        } else if (json[i] == '}') {
            --depth;
            if (depth == 0) {
                out_obj = json.substr(start, i - start + 1);
                return true;
            }
        }
    }
    return false;
}

// Extracts a top-level numeric field inside a JSON object (ignores nested sub-objects like "probabilities").
bool extract_top_level_number(const std::string& obj, const std::string& key, float& out_val) {
    if (obj.size() < 2 || obj.front() != '{') return false;
    const std::string needle = "\"" + key + "\"";
    int depth = 0;
    for (size_t i = 0; i < obj.size(); ++i) {
        if (obj[i] == '{' || obj[i] == '[') {
            ++depth;
        } else if (obj[i] == '}' || obj[i] == ']') {
            --depth;
        } else if (obj[i] == '"') {
            const size_t end = find_json_string_end(obj, i);
            if (end == std::string::npos) return false;
            if (depth == 1 && end - i + 1 == needle.size() &&
                obj.compare(i, needle.size(), needle) == 0) {
                size_t j = end + 1;
                while (j < obj.size() && std::isspace(static_cast<unsigned char>(obj[j]))) ++j;
                if (j < obj.size() && obj[j] == ':') {
                    ++j;
                    while (j < obj.size() && std::isspace(static_cast<unsigned char>(obj[j]))) ++j;
                    if (j < obj.size() && (std::isdigit(static_cast<unsigned char>(obj[j])) ||
                                           obj[j] == '-' || obj[j] == '.')) {
                        try {
                            out_val = std::stof(obj.substr(j));
                            return true;
                        } catch (...) {
                            return false;
                        }
                    }
                }
            }
            i = end;
        }
    }
    return false;
}

// Extracts a top-level string field inside a JSON object.
bool extract_top_level_string(const std::string& obj, const std::string& key, std::string& out_val) {
    if (obj.size() < 2 || obj.front() != '{') return false;
    const std::string needle = "\"" + key + "\"";
    int depth = 0;
    for (size_t i = 0; i < obj.size(); ++i) {
        if (obj[i] == '{' || obj[i] == '[') {
            ++depth;
        } else if (obj[i] == '}' || obj[i] == ']') {
            --depth;
        } else if (obj[i] == '"') {
            const size_t end = find_json_string_end(obj, i);
            if (end == std::string::npos) return false;
            if (depth == 1 && end - i + 1 == needle.size() &&
                obj.compare(i, needle.size(), needle) == 0) {
                size_t j = end + 1;
                while (j < obj.size() && std::isspace(static_cast<unsigned char>(obj[j]))) ++j;
                if (j < obj.size() && obj[j] == ':') {
                    ++j;
                    while (j < obj.size() && std::isspace(static_cast<unsigned char>(obj[j]))) ++j;
                    if (j < obj.size() && obj[j] == '"') {
                        const size_t vend = find_json_string_end(obj, j);
                        if (vend != std::string::npos) {
                            out_val = unescape_json_string(obj.substr(j + 1, vend - j - 1));
                            return true;
                        }
                    }
                }
            }
            i = end;
        }
    }
    return false;
}

bool extract_any_string_field(const std::string& json, const std::string& key, std::string& out_val) {
    const size_t start = find_json_value_start(json, key);
    if (start == std::string::npos || start >= json.size() || json[start] != '"') return false;
    const size_t end = find_json_string_end(json, start);
    if (end == std::string::npos) return false;
    out_val = unescape_json_string(json.substr(start + 1, end - start - 1));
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

std::string GeminiClient::hydrogen_endpoint() {
    return "https://generativelanguage.googleapis.com/v1beta/models/gemini-4-hydrogen:generateContent";
}

std::string GeminiClient::hydrogen_model() {
    return "gemini-4-hydrogen";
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
                val = trim_ascii(std::move(val));
                if (!val.empty()) return val;
            }
        }
        return {};
    }

    // 2. Otherwise parse line-oriented key=value / key: value (INI / dotenv style)
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        line = trim_ascii(std::move(line));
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
            val = trim_ascii(std::move(val));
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
    const std::string& definition_of_done,
    const std::string& url_or_app,
    const std::string& window_title) {
    std::ostringstream oss;
    oss << "{"
        << "\"model\":\"" << decisions_model() << "\","
        << "\"input\":\"Active task: " << json_escape(task_title)
        << "\\nDefinition of Done: " << json_escape(definition_of_done)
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

std::string GeminiClient::build_hydrogen_appeal_request(
    const std::string& task_title,
    const std::string& definition_of_done,
    const std::string& user_rebuttal,
    float prior_confidence,
    const std::string& base64_screenshot_png) {
    char conf_buf[16]{};
    std::snprintf(conf_buf, sizeof(conf_buf), "%.2f", prior_confidence);

    std::ostringstream oss;
    oss << "{"
        << "\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\""
        << "You are Lucent's fair appeal arbiter. Base decider (" << decisions_model() << ") scored "
        << conf_buf << " on Task: " << json_escape(task_title)
        << " (DoD: " << json_escape(definition_of_done) << "). "
        << "User rebuttal: " << json_escape(user_rebuttal)
        << " Reply concisely with VERDICT: PASS or VERDICT: FAIL followed by a 1-sentence reason.\"}";
    if (!base64_screenshot_png.empty()) {
        oss << ",{\"inline_data\":{\"mime_type\":\"image/png\",\"data\":\"" << base64_screenshot_png << "\"}}";
    }
    oss << "]}],"
        << "\"generationConfig\":{\"thinkingConfig\":{\"thinkingLevel\":\"low\"}}"
        << "}";
    return oss.str();
}

std::string GeminiClient::build_hydrogen_exit_request(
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
        << "\"generationConfig\":{\"thinkingConfig\":{\"thinkingLevel\":\"low\"}}"
        << "}";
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

std::string GeminiClient::parse_hydrogen_text(const std::string& json_body) {
    std::string text;
    if (extract_any_string_field(json_body, "text", text)) {
        // Collapse newlines into single spaces for clean 1-line UI presentation
        for (char& c : text) {
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        }
        return trim_ascii(std::move(text));
    }
    return {};
}

VerificationResult GeminiClient::parse_verification_response(const std::string& json_body, bool is_hydrogen_appeal) {
    VerificationResult r{};
    r.appealed = is_hydrogen_appeal;
    if (is_hydrogen_appeal) {
        r.model = hydrogen_model();
        const std::string text = parse_hydrogen_text(json_body);
        const std::string& eval_str = text.empty() ? json_body : text;

        bool pass = false;
        if (eval_str.find("VERDICT: PASS") != std::string::npos) {
            pass = true;
        } else if (eval_str.find("VERDICT: FAIL") != std::string::npos) {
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
        r.reasoning = !text.empty()
            ? text
            : (pass ? "Verified via Gemini 4 Hydrogen appeal." : "Evidence still insufficient.");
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
            ? "Verified by gemini-decision-2."
            : "Low confidence — appeal to Gemini 4 Hydrogen if needed.";
    }
    return r;
}

} // namespace lucent
