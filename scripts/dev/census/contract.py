"""Validate upload reports against rules emitted by trusted Census builds."""

import json
import zlib


MAX_COMPRESSED_BYTES = 1024 * 1024


class InvalidReport(ValueError):
    pass


def require(condition):
    if not condition:
        raise InvalidReport("Invalid Census report")


def fields(value, required, optional=()):
    require(type(value) is dict)
    required = set(required)
    require(required <= value.keys() <= required.union(optional))
    return value


def sequence(value, limit):
    require(type(value) is list and len(value) <= limit)
    return value


def choice(value, choices):
    require(type(value) is str and value in choices)
    return value


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result)
        result[key] = value
    return result


def parse_integer(text):
    require(len(text) <= 10)
    return int(text)


def reject_number(_):
    raise InvalidReport("Invalid Census report")


def bound_structure(payload):
    # Count structural tokens outside strings before allocating the parsed tree.
    depth = tokens = 0
    quoted = escaped = False
    for byte in payload:
        if quoted:
            if escaped:
                escaped = False
            elif byte == 92:
                escaped = True
            elif byte == 34:
                quoted = False
        elif byte == 34:
            quoted = True
        elif byte in (91, 123):
            depth += 1
            require(depth <= 32)
            tokens += 1
        elif byte in (93, 125):
            depth -= 1
            require(depth >= 0)
        elif byte in (44, 58):
            tokens += 1
        if tokens > 262_144:
            raise InvalidReport("Invalid Census report")


def check_wire_limit(payload, encoding, limit):
    require(type(payload) is bytes and encoding in ("identity", "gzip"))
    wire_limit = min(limit, MAX_COMPRESSED_BYTES) if encoding == "gzip" else limit
    require(0 < len(payload) <= wire_limit)


def read_report(payload, encoding, limit):
    check_wire_limit(payload, encoding, limit)
    if encoding == "gzip":
        decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
        try:
            payload = decoder.decompress(payload, limit + 1)
        except zlib.error:
            raise InvalidReport("Invalid Census report") from None
        require(decoder.eof and not decoder.unused_data and not decoder.unconsumed_tail)
    require(0 < len(payload) <= limit)
    bound_structure(payload)
    try:
        report = json.loads(payload.decode("utf-8"), object_pairs_hook=unique_object,
                            parse_int=parse_integer, parse_float=reject_number, parse_constant=reject_number)
    except (UnicodeError, json.JSONDecodeError):
        raise InvalidReport("Invalid Census report") from None
    return report, len(payload)


class ReportContract:
    COVERAGE_COUNTERS = ("files_discovered", "files_parsed", "files_failed", "files_skipped", "unresolved_calls")
    TOP_LEVEL = ("php_version", "period", "dedup_id", "environment", "composer",
                 "coverage", "application", "other_dependencies")

    def __init__(self, build_rules):
        self.rules = build_rules
        self.vocabulary = build_rules["report_vocabulary"]
        self.limits = build_rules["report_limits"]
        self.measured = self.vocabulary["measured_families"]
        self.unavailable = self.vocabulary["unavailable_families"]
        self.buckets = frozenset(self.vocabulary["buckets"])
        self.extension_names = frozenset(self.vocabulary["extension_names"])
        self.releases = {(rule["name"], rule["version"]) for rule in build_rules["composer_releases"]}
        self.ini_symbols = {
            "functions": frozenset(build_rules["functions"]),
            "class_like": frozenset(name for family in ("classes", "interfaces", "traits", "enums")
                                    for name in build_rules["symbols"][family]),
        }

    def validate(self, payload, encoding, period, dedup_id):
        report, _ = read_report(payload, encoding, self.limits["report_bytes"])
        return self.validate_report(report, period, dedup_id)

    def validate_report(self, report, period, dedup_id):
        fields(report, self.TOP_LEVEL)
        require(report["php_version"] == self.rules["php_version"])
        require(report["period"] == period and report["dedup_id"] == dedup_id)
        self.environment(report["environment"])
        self.composer(report["composer"])
        coverage = fields(report["coverage"], ("application", "other_dependencies"))
        for group in ("application", "other_dependencies"):
            data = report[group]
            measured = group == "application" or data is not None
            self.coverage(coverage[group], measured)
            if measured:
                self.group(data)
                require(data["architecture"]["files"] == coverage[group]["files_parsed"])
        extensions = report["environment"]["extensions"]
        parsed_source = any(item["files_parsed"] not in (None, "0") for item in coverage.values())
        require((extensions["referenced"] is not None) == parsed_source)
        require(report["composer"] is not None or extensions["required"] is None)
        return report

    def count(self, value, positive=False):
        choice(value, self.buckets)
        require(not positive or value != "0")

    def environment(self, value):
        expected = self.vocabulary["environment"]
        environment = fields(value, expected)
        for key, expected_value in expected.items():
            if key not in ("ini", "unrecognized_ini_count", "extensions"):
                require(type(environment[key]) is type(expected_value) and environment[key] == expected_value)
        extensions = fields(environment["extensions"], expected["extensions"])
        for key in ("compiled_in", "loaded", "pdo_drivers"):
            require(extensions[key] == expected["extensions"][key])
        for key in ("configured", "required", "referenced"):
            names = extensions[key]
            if names is not None:
                approved = [choice(name, self.extension_names) for name in sequence(names, len(self.extension_names))]
                require(approved == sorted(set(approved)))
        require((extensions["configured"] is None) == (environment["ini"] is None))
        if environment["ini"] is None:
            require(environment["unrecognized_ini_count"] is None)
            return
        self.count(environment["unrecognized_ini_count"])
        domains = self.vocabulary["ini_domains"]
        for name, raw_observation in fields(environment["ini"], (), domains).items():
            observation = fields(raw_observation, ("value", "explicit", "differs_from_default", "source"))
            require(observation["explicit"] is True and observation["differs_from_default"] is None
                    and observation["source"] == "configuration")
            value = observation["value"]
            domain = domains[name]
            if type(domain) is dict:
                if value is not None:
                    selected = fields(value, ("known", "other_count"))
                    names = self.ini_symbols[domain["symbols"]]
                    known = [choice(item, names) for item in sequence(selected["known"], domain["max_known"])]
                    require(known == sorted(set(known)))
                    self.count(selected["other_count"])
            else:
                require(any(type(value) is type(candidate) and value == candidate for candidate in domain))

    def composer(self, value):
        if value is None:
            return
        composer = fields(value, ("autoload", "packages", "unrecognized_package_count"))
        self.count(composer["unrecognized_package_count"])
        autoload = fields(composer["autoload"], ("psr-4", "psr-0", "classmap", "files", "custom"))
        require(autoload["custom"] is None)
        kinds = {type(autoload[key]) for key in ("psr-4", "psr-0", "classmap", "files")}
        require(kinds == {bool} or kinds == {type(None)})
        packages = set()
        for package in sequence(composer["packages"], len(self.releases)):
            row = fields(package, ("name", "version", "content"))
            require(type(row["name"]) is str and type(row["version"]) is str)
            release = (row["name"], row["version"])
            require(release in self.releases and release not in packages)
            packages.add(release)
            choice(row["content"], ("locked_only", "locally_measured", "verified_public"))

    def coverage(self, value, measured):
        coverage = fields(value, (*self.COVERAGE_COUNTERS, "complete", "families"))
        require(coverage["complete"] is False)
        for name in self.COVERAGE_COUNTERS:
            if measured:
                self.count(coverage[name])
            else:
                require(coverage[name] is None)
        families = fields(coverage["families"], (*self.measured, *self.unavailable))
        for name in self.measured:
            require(families[name] == ("partial" if measured else "unavailable"))
        for name in self.unavailable:
            require(families[name] == "unavailable")

    def group(self, value):
        group = fields(value, (*self.measured, *self.unavailable))
        require(all(group[name] is None for name in self.unavailable))
        guards = fields(group["guards"], (), self.vocabulary["guards"])
        for count in guards.values():
            self.count(count, positive=True)
        call_shapes = self.calls(group["functions"], "functions", guards) + self.calls(group["methods"], "methods", guards)
        require(call_shapes <= self.limits["call_shapes"])
        self.symbols(group["symbols"])
        self.class_names(group["class_name_resolution"])
        for count in fields(group["syntax"], self.rules["syntax"]).values():
            self.count(count)
        self.grouped_attributes(group["grouped_attributes"])
        self.array_offsets(group["array_offsets"])
        self.increments(group["increments"])
        self.redeclarations(group["constant_redeclarations"])
        self.architecture(group["architecture"])
        keywords = fields(group["keyword_matches"], (), self.rules["keyword_candidates"])
        for contexts in keywords.values():
            matches = fields(contexts, (), self.rules["keyword_contexts"])
            require(matches)
            for count in matches.values():
                self.count(count, positive=True)

    def calls(self, value, family, guards):
        signatures = self.rules[family]
        rows = fields(value, (), signatures)
        shapes = 0
        for name, raw_entry in rows.items():
            entry = fields(raw_entry, ("calls", "other_uses"))
            catalogue = self.rules["method_catalogue"].get(name) if family == "methods" else None
            use_kinds = ("first_class_callable", "string_callable") if catalogue else ("first_class_callable",)
            uses = fields(entry["other_uses"], (), use_kinds)
            for count in uses.values():
                self.count(count, positive=True)
            calls = sequence(entry["calls"], self.limits["call_shapes"])
            require(calls or uses)
            shapes += len(calls) + len(uses)
            require(shapes <= self.limits["call_shapes"])
            signature = signatures[name] or []
            selectors = self.rules["function_selectors"].get(name, {}) if family == "functions" else {}
            serialized = family == "functions" and name == "unserialize"
            output_callback = family == "functions" and name == "ob_start"
            reflected = self.vocabulary["reflection_methods"].get(name) if family == "methods" else None
            keys = ("count", "resolution", "arguments", "result_use")
            if family == "methods":
                keys += ("receiver",)
            seen = set()
            for raw_call in calls:
                optional = ("guard", "relations") if output_callback or reflected else ("guard",)
                call = fields(raw_call, keys, optional)
                self.count(call["count"], positive=True)
                catalogued_only = catalogue and not catalogue["registered"]
                require(call["resolution"] == ("possible" if catalogued_only else "confirmed"))
                choice(call["result_use"], self.vocabulary["result_uses"])
                if "guard" in call:
                    require(not catalogued_only)
                    choice(call["guard"], guards)
                    if call["guard"] == "member_exists":
                        require(reflected == "constant" and name != "ReflectionClass::hasConstant" and "relations" in call)
                if family == "methods":
                    require(call["receiver"] == name.split("::", 1)[0])
                self.arguments(call["arguments"], signature, selectors, serialized)
                if "relations" in call:
                    if output_callback:
                        self.output_callback(call)
                    else:
                        self.reflected_member(call, reflected)
                self.add_tuple(seen, call)
        return shapes

    def output_callback(self, call):
        callback = call["arguments"][0]
        require(callback["parameter"] == "callback" and callback["form"] != "omitted")
        require((callback["types"], callback["expression"]) in ((["object"], "closure"), (["string"], "literal")))
        relations = sequence(call["relations"], 1)
        require(len(relations) == 1)
        effect = fields(relations[0], ("kind", "return_types", "direct_output", "transitive_output", "fallthrough"))
        require(effect["kind"] == "callback_effect")
        allowed = self.vocabulary["offset_types"]
        observed = self.distinct_choices(effect["return_types"], allowed)
        require(observed and observed == sorted(observed, key=allowed.index))
        for key in ("direct_output", "transitive_output", "fallthrough"):
            require(effect[key] is None or type(effect[key]) is bool)

    def reflected_member(self, call, kind):
        relations = sequence(call["relations"], 1)
        require(len(relations) == 1)
        member = fields(relations[0], ("kind", "member_static", "object_relation", "member_exists", "default_value"))
        require(member["kind"] == "reflected_member")
        for key in ("member_static", "member_exists"):
            require(member[key] is None or type(member[key]) is bool)
        relation = choice(member["object_relation"], self.vocabulary["object_relations"])
        default = choice(member["default_value"], self.vocabulary["member_defaults"])
        if kind == "constant":
            require(member["member_static"] is True and relation == "unknown" and default == "unknown")
        elif member["member_exists"] is not True:
            require(member["member_static"] is None and relation == "unknown" and default == "unknown")
        if relation != "unknown":
            require(kind == "property_setter" and call["arguments"][0].get("types") == ["object"])

    def arguments(self, value, signature, selectors, serialized=False):
        arguments = sequence(value, self.limits["call_arguments"])
        variadic = bool(signature and signature[-1]["variadic"])
        fixed = len(signature) - variadic
        require(len(arguments) >= fixed if variadic else len(arguments) == fixed)
        for position, raw_argument in enumerate(arguments):
            argument = fields(raw_argument, ("parameter", "form"),
                              ("types", "traits", "expression", "public_selector", "variadic_index"))
            form = choice(argument["form"], self.vocabulary["argument_forms"])
            parameter = signature[min(position, fixed)] if variadic else signature[position]
            require(argument["parameter"] == parameter["name"])
            if form == "omitted":
                require(position < fixed and parameter["optional"])
                fields(argument, ("parameter", "form"))
                continue
            required = ("parameter", "form", "types", "traits", "expression")
            if position >= fixed:
                required += ("variadic_index",)
                require(type(argument.get("variadic_index")) is int
                        and argument["variadic_index"] == position - fixed and form == "positional")
            fields(argument, required, ("public_selector",))
            traits = {key: argument[key] for key in ("types", "traits", "expression")}
            if serialized and position == 0 and type(traits["traits"]) is list and len(traits["traits"]) == 2:
                require(traits["types"] == ["string"] and traits["expression"] == "literal" and traits["traits"][0] == "multiple_bytes")
                choice(traits["traits"][1], self.vocabulary["serialized_traits"])
            else:
                require(traits in self.vocabulary["argument_values"])
            if "public_selector" in argument:
                choice(argument["public_selector"], selectors.get(parameter["name"], ()))
                require(traits == {"types": ["string"], "traits": ["multiple_bytes"], "expression": "literal"})

    def symbols(self, value):
        families = fields(value, self.rules["symbols"])
        total = 0
        for family, observations in families.items():
            for uses in fields(observations, (), self.rules["symbols"][family]).values():
                counts = fields(uses, (), self.vocabulary["symbol_uses"])
                require(counts)
                total += len(counts)
                require(total <= self.limits["symbol_uses"])
                for count in counts.values():
                    self.count(count, positive=True)

    def class_names(self, value):
        seen = set()
        forms = len(self.vocabulary["class_name_forms"]) - 1
        imports = len(self.vocabulary["class_imports"]) - 1
        resolutions = len(self.vocabulary["class_resolutions"]) - 1
        other_operands = len(self.vocabulary["class_operands"]) - 1
        for row in sequence(value, (forms + imports) * resolutions + other_operands):
            fields(row, ("count", "operand", "name_form", "import_match", "resolution"))
            self.count(row["count"], positive=True)
            for key, domain in (("operand", "class_operands"), ("name_form", "class_name_forms"),
                                ("import_match", "class_imports"), ("resolution", "class_resolutions")):
                choice(row[key], self.vocabulary[domain])
            form, match, resolution = row["name_form"], row["import_match"], row["resolution"]
            if row["operand"] == "name":
                require(form != "not_applicable" and resolution != "unknown")
                require(match == "none" or (match, form) in (("class", "unqualified"), ("prefix", "qualified")))
            else:
                require((form, match, resolution) == ("not_applicable", "none", "unknown"))
            self.add_tuple(seen, row)

    def grouped_attributes(self, value):
        seen = set()
        targets = self.vocabulary["attribute_targets"]
        for row in sequence(value, len(targets) * len(self.buckets)):
            fields(row, ("count", "target", "declarations"))
            self.count(row["count"], positive=True)
            choice(row["target"], targets)
            choice(row["declarations"], self.buckets - {"0", "1"})
            self.add_tuple(seen, row)

    def array_offsets(self, value):
        seen = set()
        operations, types = self.vocabulary["offset_operations"], self.vocabulary["offset_types"]
        for row in sequence(value, len(operations) * len(types) ** 2):
            fields(row, ("count", "operation", "container_types", "key_types"))
            self.count(row["count"], positive=True)
            choice(row["operation"], operations)
            for key in ("container_types", "key_types"):
                variants = sequence(row[key], 1)
                require(len(variants) == 1)
                choice(variants[0], types)
            self.add_tuple(seen, row)

    def increments(self, value):
        seen = set()
        operators = self.vocabulary["increment_operators"]
        types = self.vocabulary["offset_types"]
        traits = self.vocabulary["increment_traits"]
        for row in sequence(value, len(operators) * (len(types) + len(traits))):
            fields(row, ("count", "operator", "operand_types", "traits"))
            self.count(row["count"], positive=True)
            choice(row["operator"], operators)
            operands = sequence(row["operand_types"], 1)
            require(len(operands) == 1)
            operand = choice(operands[0], types)
            for trait in sequence(row["traits"], 1 if operand == "string" else 0):
                choice(trait, traits)
            self.add_tuple(seen, row)

    def redeclarations(self, value):
        seen = set()
        kinds = self.vocabulary["declaration_kinds"]
        overlap = self.vocabulary["declaration_overlap"]
        max_pairs = len(kinds) * (len(kinds) + 1) // 2
        for row in sequence(value, max_pairs * len(overlap)):
            fields(row, ("count", "declarations", "overlap"))
            self.count(row["count"], positive=True)
            pair = sequence(row["declarations"], 2)
            require(len(pair) == 2)
            left, right = (choice(kind, kinds) for kind in pair)
            require(kinds.index(left) <= kinds.index(right))
            require("class_constant" not in pair or left == right)
            choice(row["overlap"], overlap)
            self.add_tuple(seen, row)

    @staticmethod
    def distinct_choices(value, choices):
        items = [choice(item, choices) for item in sequence(value, len(choices))]
        require(len(set(items)) == len(items))
        return items

    def architecture(self, value):
        rules = self.rules["architecture"]
        shape_limit = rules["max_shapes"]
        types = rules["types"]
        methods = rules["magic_methods"]
        architecture = fields(value, ("files", "lines", "namespaces", "psr4", "declarations",
                                      "types", "properties", "magic_method_bodies"))
        self.count(architecture["files"])
        choice(architecture["lines"], (self.buckets - {"501+"}) | {"501-10000", "10001+"})
        for count in fields(architecture["namespaces"], ("namespaced_files", "global_files", "distinct_namespaces")).values():
            self.count(count)
        for count in fields(architecture["psr4"], rules["psr4_categories"]).values():
            self.count(count)
        for histogram in fields(architecture["types"], rules["type_slots"]).values():
            for count in fields(histogram, (), types).values():
                self.count(count, positive=True)

        seen = set()
        for row in sequence(architecture["declarations"], shape_limit):
            self.architecture_declaration(row, rules)
            self.add_tuple(seen, row)

        seen.clear()
        for row in sequence(architecture["properties"], shape_limit):
            fields(row, ("count", "type", "visibility", "static", "readonly", "default", "promoted", "hooks"))
            self.count(row["count"], positive=True)
            choice(row["type"], types)
            choice(row["visibility"], ("public", "protected", "private"))
            for flag in ("static", "readonly", "promoted"):
                require(type(row[flag]) is bool)
            choice(row["default"], rules["property_defaults"])
            self.distinct_choices(row["hooks"], ("get", "set"))
            self.add_tuple(seen, row)

        seen.clear()
        for row in sequence(architecture["magic_method_bodies"], shape_limit):
            fields(row, ("count", "method", "return_types", "fallthrough"))
            self.count(row["count"], positive=True)
            choice(row["method"], methods)
            require(self.distinct_choices(row["return_types"], types))
            require(row["fallthrough"] is None or type(row["fallthrough"]) is bool)
            self.add_tuple(seen, row)

    def architecture_declaration(self, row, rules):
        required = ("count", "kind", "namespaced", "modifiers")
        members = ("uses_traits", "magic_methods", "public_interface_methods")
        relations = ("extends", "implements", "inheritance_depth", "backing_type")
        fields(row, required, (*members, *relations))
        self.count(row["count"], positive=True)
        kind = choice(row["kind"], rules["declaration_kinds"])
        require(type(row["namespaced"]) is bool)
        self.distinct_choices(row["modifiers"], rules["modifiers"])
        if kind not in ("class", "interface", "trait", "enum", "anonymous_class"):
            fields(row, required)
            return

        classes = self.rules["symbols"]["classes"]
        interfaces = self.rules["symbols"]["interfaces"]
        if kind == "interface":
            fields(row, (*required, *members), ("extends",))
            if "extends" in row:
                choice(row["extends"], (*interfaces, "unknown"))
            implements = []
        else:
            required = (*required, *members, "extends", "implements")
            if kind in ("class", "anonymous_class"):
                required = (*required, "inheritance_depth")
            elif kind == "enum":
                required = (*required, "backing_type")
            fields(row, required)
            if row["extends"] is not None:
                choice(row["extends"], (*classes, "unknown"))
            implements = [choice(item, (*interfaces, "unknown")) for item in sequence(row["implements"], 64)]
        if "inheritance_depth" in row:
            choice(row["inheritance_depth"], self.buckets | {"unknown"})
        if row.get("backing_type") is not None:
            choice(row["backing_type"], ("int", "string", "unknown"))
        for trait in sequence(row["uses_traits"], 64):
            choice(trait, ("unknown",))
        self.distinct_choices(row["magic_methods"], rules["magic_methods"])
        for method in self.distinct_choices(row["public_interface_methods"], rules["public_interface_methods"]):
            require(method.split("::", 1)[0] in implements)

    @staticmethod
    def add_tuple(seen, row):
        key = json.dumps({k: v for k, v in row.items() if k != "count"}, sort_keys=True)
        require(key not in seen)
        seen.add(key)


class ReportAdmission:
    """Match the entire report against one server-supplied build contract."""

    def __init__(self, build_rules):
        if type(build_rules) is dict:
            build_rules = (build_rules,)
        profiles = [ReportContract(rules) for rules in build_rules]
        if not profiles:
            raise ValueError("At least one trusted Census build is required")
        self.limits = {"report_bytes": max(profile.limits["report_bytes"] for profile in profiles)}
        self.by_version = {}
        for profile in profiles:
            self.by_version.setdefault(profile.rules["php_version"], []).append(profile)

    def validate(self, payload, encoding, period, dedup_id):
        report, decoded_size = read_report(payload, encoding, self.limits["report_bytes"])
        fields(report, ReportContract.TOP_LEVEL)
        version = choice(report["php_version"], self.by_version)
        require(report["period"] == period and report["dedup_id"] == dedup_id)
        for profile in self.by_version[version]:
            if max(decoded_size, len(payload)) > profile.limits["report_bytes"]:
                continue
            try:
                return profile.validate_report(report, period, dedup_id)
            except InvalidReport:
                continue
        raise InvalidReport("Invalid Census report")
