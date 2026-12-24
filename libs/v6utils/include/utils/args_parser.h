#pragma once

#include <map>
#include <set>
#include <string>
#include <any>
#include <vector>

namespace dev
{

	class ArgsParser
	{
	private:
		using ArgName = std::string;
		using ArgHelp = std::string;
		enum class ArgType : unsigned {
			INT = 0,
			DOUBLE,
			STRING,
			STRING_LIST,
			END
		};
		const char* ArgTypeStr[static_cast<size_t>(ArgType::END)] = {
			"int",
			"double",
			"string",
			"string list"
		};
		using Required = bool;
		// All values collected for an argument (empty for a bare flag)
		using ArgValues = std::vector<std::string>;

		std::map <ArgName, ArgValues> m_args;
		std::set<std::string> m_knownArgs;
		// positional (no leading '-') arguments; collected only to report them
		// as unsupported in CheckUnknownArgs()
		std::vector<std::string> m_positional;
		std::string m_help;
		bool m_requirementSatisfied = true;

	public:
		ArgsParser(int& _argc, char** _argv, const std::string& _description);

		auto GetString(const std::string& _arg,
			const ArgHelp&,
			const bool _required = true,
			const std::string& _defaultV = "")
			-> const std::string;

		// Returns all values passed after the argument (e.g. -arg v1 v2 v3).
		// An empty vector is returned when the argument is missing or has no values.
		auto GetStringList(const std::string& _arg,
			const ArgHelp&,
			const bool _required = true,
			const std::string& _defaultV = "")
			-> std::vector<std::string>;

		double GetDouble(const std::string& _arg,
			const ArgHelp&,
			const bool _required = true,
			const double _defaultV = 0.0);

		int GetInt(const std::string& _arg,
			const ArgHelp&,
			const bool _required = true,
			const int _defaultV = 0);

		void RequirementMsg(const std::string& _arg);

		void AddParamToHelp(const std::string& _arg,
			ArgType _type, Required _required, std::any _default,
			const ArgHelp& _help);

		void AddDescriptionToHelp(const std::string& _description);

		void PrintHelp() const;

		bool IsRequirementSatisfied() const;

		bool HasFlag(const std::string& _arg, const std::string& _help = "");

		bool CheckUnknownArgs() const;

		// deleted to prevent implicit convertion into bool type of the _required parameter in case thee user mixed up the parameters
		template <typename T>
		double GetDouble(const std::string& _arg,
			const T _required = true,
			const double _defaultV = 0.0) = delete;

		// deleted to prevent implicit convertion into bool type of the _required parameter in case thee user mixed up the parameters
		template <typename T>
		int GetInt(const std::string& _arg,
			const T _required = true,
			const int _defaultV = 0) = delete;
	};

}