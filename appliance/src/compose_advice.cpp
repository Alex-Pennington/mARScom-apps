// The advisor (compose.h): an AI helper or anything else that explains a
// field or an issue, and the built-in words for when there is none. The
// program only: nothing here writes a message.
#include "compose.h"
#include "compose_form.h"

#include "json.h"
#include "run_program.h"

#include <mutex>

namespace pna {
namespace compose {

namespace {
std::mutex g_advisor_mu;
std::shared_ptr<Advisor> g_advisor;

class ProgramAdvisor : public Advisor {
public:
    explicit ProgramAdvisor(std::vector<std::string> argv) : argv_(std::move(argv)) {}
    std::string name() const override { return argv_.empty() ? "program" : "program " + argv_[0]; }
    bool advise(const AdviceRequest& req, std::string& text, std::string* error) override {
        if (argv_.empty()) {
            if (error) *error = "no advisor program set";
            return false;
        }
        std::vector<std::string> a = argv_;
        a.push_back(advice_json(req));
        RunResult rr = run_program(a, 10000);
        if (!rr.started) {
            if (error) *error = "the advisor program couldn't be started";
            return false;
        }
        if (rr.timed_out) {
            if (error) *error = "the advisor program took longer than 10 seconds";
            return false;
        }
        if (rr.exit_code != 0) {
            if (error) *error = "the advisor program failed (exit " + std::to_string(rr.exit_code) + ")";
            return false;
        }
        std::string out = trim(rr.out);
        JsonValue j;
        if (!out.empty() && out[0] == '{' && parse_json(out, j) && j.is_object()) {
            const JsonValue* t = j.get("text");
            if (!t || t->type != JsonValue::Type::String) {
                if (error) *error = "the advisor program's reply has no text";
                return false;
            }
            out = trim(t->s);
        }
        if (out.empty()) {
            if (error) *error = "the advisor program gave no answer";
            return false;
        }
        if (out.size() > 4000) out = out.substr(0, 4000);
        text = out;
        return true;
    }

private:
    std::vector<std::string> argv_;
};
}  // namespace

void set_advisor(std::shared_ptr<Advisor> a) {
    std::lock_guard<std::mutex> lk(g_advisor_mu);
    g_advisor = std::move(a);
}

std::shared_ptr<Advisor> advisor() {
    std::lock_guard<std::mutex> lk(g_advisor_mu);
    return g_advisor;
}

std::shared_ptr<Advisor> program_advisor(const std::vector<std::string>& argv) {
    return std::make_shared<ProgramAdvisor>(argv);
}

std::string advice_json(const AdviceRequest& req) {
    JsonWriter w;
    w.begin_object()
        .field("kind", req.kind)
        .field("field", req.field)
        .field("question", req.question)
        .field("template", req.draft.template_id)
        .field("procedure", req.draft.procedure);
    for (const TemplateDef& d : station_catalog().templates) {
        if (d.t.id != req.draft.template_id) continue;
        w.field("template_title", d.t.title).field("template_summary", d.t.summary);
        for (auto& f : d.fields)
            if (f.key == req.field) w.field("field_label", f.label).field("field_hint", f.hint).field("field_example", f.example);
    }
    w.begin_array("values");
    for (auto& kv : req.draft.values) w.begin_object().field("key", kv.first).field("value", kv.second).end_object();
    w.end_array();
    w.begin_array("issues");
    for (auto& i : req.issues)
        w.begin_object()
            .field("field", i.field)
            .field("level", i.level)
            .field("text", i.text)
            .field("fix", i.fix)
            .field("example", i.example)
            .end_object();
    w.end_array().end_object();
    return w.str();
}

std::string builtin_advice(const AdviceRequest& req, const Context& ctx) {
    std::string out;
    if (req.kind == "suggest")
        out = "No helper is set up to suggest wording, so here is what the form asks for. ";
    std::string err;
    std::vector<Field> fields = form(req.draft.template_id, req.draft.procedure, ctx, &err);
    if (fields.empty()) return out + err;
    if (!req.field.empty()) {
        for (auto& f : fields) {
            if (f.key != req.field) continue;
            out += f.label + ": " + f.hint;
            if (!f.example.empty()) out += " For example: " + f.example + ".";
            if (!f.choices.empty()) out += " Choices: " + join(f.choices, ", ") + ".";
            if (!f.required) out += " You can leave it empty.";
            for (auto& i : req.issues)
                if (i.field == f.key) out += " " + i.text + " " + i.fix;
            return out;
        }
        return out + "This form has no field called \"" + req.field + "\".";
    }
    const Template* t = find_template(req.draft.template_id);
    out += t->title + ": " + t->summary;
    std::vector<const Issue*> errors;
    for (auto& i : req.issues)
        if (i.level == "error") errors.push_back(&i);
    if (errors.empty()) {
        if (!req.issues.empty() || !req.draft.values.empty()) out += " Nothing stops it being sent.";
    } else {
        out += " To finish it:";
        for (size_t i = 0; i < errors.size(); ++i)
            out += " " + std::to_string(i + 1) + ". " + errors[i]->text + " " + errors[i]->fix;
    }
    return out;
}

}  // namespace compose
}  // namespace pna
