#include <format>
#include <iostream>

#include "utils/args_parser.h"
#include "utils/utils.h"

dev::ArgsParser::ArgsParser(int& _argc, char** _argv,
	const std::string& _description)
{
	AddDescriptionToHelp(_description);

	auto argc = static_cast<size_t>(_argc);

	for (size_t i = 1; i < argc; i++)
	{
		// wait for the first param name
		if (_argv[i][0] == '-')
		{
			const char* nameStart = _argv[i] + 1;
			if (*nameStart == '-') nameStart++; // handle --param style
			const std::string paramName = nameStart;
			ArgValues values;

			// collect all values following the parameter up to the next parameter
			while (i + 1 < argc && _argv[i+1][0] != '-')
			{
				i++;
				values.emplace_back(_argv[i]);
			}

			m_args.emplace(paramName, std::move(values));
		}
		else
		{
			m_positional.push_back(_argv[i]);
		}
	}
}

void dev::ArgsParser::RequirementMsg(const std::string& _arg)
{
	std::cout << std::format(
		"Required parameter \"{}\" or its value was not provided.\n", _arg);
	m_requirementSatisfied = false;
}

auto dev::ArgsParser::GetString(const std::string& _arg,
	const ArgHelp& _help, const bool _required, const std::string& _defaultV)
->const std::string
{
	m_knownArgs.insert(_arg);
	AddParamToHelp(_arg, ArgType::STRING, _required, _defaultV, _help );

	if (!m_args.contains(_arg) || m_args[_arg].empty())
	{
		if (_required) ArgsParser::RequirementMsg(_arg);
		return _defaultV;
	}

	return m_args[_arg][0];
}

auto dev::ArgsParser::GetStringList(const std::string& _arg,
	const ArgHelp& _help, const bool _required, const std::string& _defaultV)
	-> std::vector<std::string>
{
	m_knownArgs.insert(_arg);
	AddParamToHelp(_arg, ArgType::STRING_LIST, _required, _defaultV, _help);

	if (!m_args.contains(_arg) || m_args[_arg].empty())
	{
		if (_required) ArgsParser::RequirementMsg(_arg);
		return {};
	}

	return m_args[_arg];
}

double dev::ArgsParser::GetDouble(const std::string& _arg,
	const ArgHelp& _help, const bool _required, const double _defaultV)
{
	m_knownArgs.insert(_arg);
	AddParamToHelp(_arg, ArgType::DOUBLE, _required, _defaultV, _help );

	if (!m_args.contains(_arg) || m_args[_arg].empty())
	{
		if (_required) ArgsParser::RequirementMsg(_arg);
		return _defaultV;
	}

	return strtod(m_args[_arg][0].c_str(), nullptr);
}

int dev::ArgsParser::GetInt(const std::string& _arg,
	const ArgHelp& _help, const bool _required, const int _defaultV)
{
	m_knownArgs.insert(_arg);
	AddParamToHelp(_arg, ArgType::INT, _required, _defaultV, _help );

	if (!m_args.contains(_arg) || m_args[_arg].empty())
	{
		if (_required) ArgsParser::RequirementMsg(_arg);
		return _defaultV;
	}
	return static_cast<int>(strtol(m_args[_arg][0].c_str(), nullptr, 0));
}

void dev::ArgsParser::AddDescriptionToHelp(const std::string& _description)
{
	m_help += "Help:\n";
	m_help += "Description:\n";
	m_help += std::format("{}\n\n", _description);
	m_help += "format: -paramName <value> or -h, -help to show this guide.\n";
	m_help += "Parameters:\n";
}

void dev::ArgsParser::AddParamToHelp(const std::string& _arg,
	ArgType _type, Required _required, std::any _default, const ArgHelp& _help)
{
	std::string defaultStr;
	if (_type == ArgType::DOUBLE) defaultStr = std::to_string(std::any_cast<double>(_default));
	if (_type == ArgType::INT) defaultStr = std::to_string(std::any_cast<int>(_default));
	if (_type == ArgType::STRING || _type == ArgType::STRING_LIST) defaultStr = std::any_cast<std::string>(_default);

	m_help += std::format("-{} \n\ttype: {}, required: {}, default: {}\n{}\n\n",
		_arg,
		ArgTypeStr[static_cast<size_t>(_type)],
		_required ? "true" : "false",
		_required ? "no default" : defaultStr,
		("\t" + _help));
}

void dev::ArgsParser::PrintHelp() const
{
	if (!m_args.contains("help") &&
		!m_args.contains("h") &&
		!m_args.empty() &&
		m_requirementSatisfied) return;

	std::cout << std::format("\n{}\n", m_help);
}

bool dev::ArgsParser::IsRequirementSatisfied() const
{
	PrintHelp();
	return m_requirementSatisfied;
}

bool dev::ArgsParser::HasFlag(const std::string& _arg, const std::string& _help)
{
	m_knownArgs.insert(_arg);
	if (!_help.empty()) {
		m_help += std::format("--{} \n\ttype: flag\n\t{}\n\n", _arg, _help);
	}
	return m_args.contains(_arg);
}

bool dev::ArgsParser::CheckUnknownArgs() const
{
	bool allKnown = true;
	for (const auto& [name, value] : m_args) {
		if (name == "h" || name == "help") continue;
		if (!m_knownArgs.contains(name)) {
			std::cerr << std::format("Error: unknown argument: --{}\n", name);
			allKnown = false;
		}
	}
	// positional arguments (without the leading '-') are not supported
	for (const auto& positional : m_positional) {
		std::cerr << std::format("Error: unsupported argument: {}\n", positional);
		allKnown = false;
	}
	if (!allKnown) {
		std::cout << std::format("\n{}\n", m_help);
	}
	return allKnown;
}