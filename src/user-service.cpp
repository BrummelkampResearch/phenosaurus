/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2022 NKI/AVL, Netherlands Cancer Institute
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "user-service.hpp"

#include "db-connection.hpp"
#include "mrsrc.hpp"
#include "screen-analyzer.hpp"
#include "screen-service.hpp"

#include <chrono>
#include <exception>
#include <format>
#include <mailio/message.hpp>
#include <mailio/smtp.hpp>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <zeep/crypto.hpp>
#include <zeep/el/object.hpp>
#include <zeep/el/serializer.hpp>
#include <zeep/http/html-controller.hpp>
#include <zeep/http/login-controller.hpp>
#include <zeep/http/reply.hpp>
#include <zeep/logger.hpp>

// --------------------------------------------------------------------

const int
	kIterations = 600'000,
	kKeyLength = 32;

// --------------------------------------------------------------------

namespace
{
const double kMinimalPasswordEntropy = 50;
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp)
const std::set<std::string> kAmbiguous{ "B", "8", "G", "6", "I", "1", "l", "0", "O", "Q", "D", "S", "5", "Z", "2" };
const std::vector<std::string> kVowels{ "a", "ae", "ah", "ai", "e", "ee", "ei", "i", "ie", "o", "oh", "oo", "u" };
const std::vector<std::string> kConsonants{ "b", "c", "ch", "d", "f", "g", "gh", "h", "j", "k", "l", "m", "n", "ng", "p", "ph", "qu", "r", "s", "sh", "t", "th", "v", "w", "x", "y", "z" };
const std::vector<char> kSymbols{ '!', '"', '#', '$', '%', '&', '\'', '(', ')', '*', '+', ',', '-', '.', '/', ':', ';', '<', '=', '>', '?', '@', '[', '\\', ']', '^', '_', '`', '{', '|', '}', '~' };

std::regex kEmailRX(R"((?:[a-z0-9!#$%&'*+/=?^_`{|}~-]+(?:\.[a-z0-9!#$%&'*+/=?^_`{|}~-]+)*|"(?:[\x01-\x08\x0b\x0c\x0e-\x1f\x21\x23-\x5b\x5d-\x7f]|\\[\x01-\x09\x0b\x0c\x0e-\x7f])*")@(?:(?:[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\.)+[a-z0-9](?:[a-z0-9-]*[a-z0-9])?|\[(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?|[a-z0-9-]*[a-z0-9]:(?:[\x01-\x08\x0b\x0c\x0e-\x1f\x21-\x5a\x53-\x7f]|\\[\x01-\x09\x0b\x0c\x0e-\x7f])+)\]))", std::regex::icase);
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp)
} // namespace

// --------------------------------------------------------------------

void SetStdinEcho(bool inEnable)
{
	struct termios tty;
	::tcgetattr(STDIN_FILENO, &tty);
	if (not inEnable)
		tty.c_lflag &= ~ECHO;
	else
		tty.c_lflag |= ECHO;

	(void)::tcsetattr(STDIN_FILENO, TCSANOW, &tty);
}

bool askYesNo(const std::string &msg, bool defaultYes)
{
	std::string yesno;
	std::cout << msg << (defaultYes ? " [Y/n]: " : " [y/N]: ");
	std::cout.flush();
	std::getline(std::cin, yesno);

	return yesno.empty() ? defaultYes : zeep::iequals(yesno, "y") or zeep::iequals(yesno, "yes");
}

std::string ask(const std::string &msg, std::string defaultAnswer = {})
{
	std::cout << msg;
	if (defaultAnswer.empty())
		std::cout << ": ";
	else
		std::cout << " [" << defaultAnswer << "]: ";
	std::cout.flush();

	std::string answer;
	std::getline(std::cin, answer);
	return answer.empty() ? defaultAnswer : answer;
}

std::string askPassword(const std::string &old_password = "")
{
	std::string password;

	for (;;)
	{
		for (;;)
		{
			std::cout << "Password ";
			if (not old_password.empty())
				std::cout << "[********]: ";
			else
				std::cout << ": ";
			std::cout.flush();
			SetStdinEcho(false);
			std::getline(std::cin, password);
			std::cout << '\n';
			if (password.empty())
				password = old_password;
			if (not password.empty())
				break;
			std::cout << "Empty passwords are not allowed\n";
		}

		if (not user_service::isValidPassword(password))
		{
			std::cout << "Not a valid password, should be at least 8 characters long and contain letters, digits and special characters\n";
			continue;
		}

		if (password != old_password)
		{
			std::string pwcheck;
			std::cout << "Password (check): ";
			std::cout.flush();
			SetStdinEcho(false);
			std::getline(std::cin, pwcheck);
			std::cout << '\n';

			if (password != pwcheck)
			{
				std::cout << "passwords do not match\n";
				continue;
			}
		}

		break;
	}

	SetStdinEcho(true);

	return password;
}

std::string askPasswordSimple()
{
	std::string password;

	std::cout << "Password: ";
	std::cout.flush();
	SetStdinEcho(false);
	std::getline(std::cin, password);
	std::cout << '\n';

	SetStdinEcho(true);

	return password;
}

// --------------------------------------------------------------------

std::unique_ptr<user_service> user_service::s_instance;

void user_service::init()
{
	s_instance.reset(new user_service());
}

user_service &user_service::instance()
{
	return *s_instance;
}

zeep::http::user_details user_service::load_user(const std::string &username) const
{
	zeep::http::user_details result;

	try
	{
		pqxx::transaction tx(db_connection::instance());

		auto r = tx.exec(
					   std::format("SELECT password, admin "
								   "FROM public.users "
								   "WHERE username = {} AND active = true",
						   tx.quote(username)))
		             .one_row();
		tx.commit();

		result.username = username;
		result.password = r.at("password").as<std::string>();
		result.roles.insert("USER");
		if (r.at("admin").as<bool>())
			result.roles.insert("ADMIN");
	}
	catch (pqxx::broken_connection &ex)
	{
		zeep::log_manager::error_log()->warn(ex.what());
		db_connection::instance().reset();

		throw;
	}
	catch (const pqxx::unexpected_rows &ex)
	{
		zeep::log_manager::error_log()->warn("Error loading user \"{}\": {}", username, ex.what());
		throw unknown_user();
	}

	return result;
}

std::string user_service::create_password_hash(const std::string &password)
{
	zeep::http::pbkdf2_sha256_password_encoder enc(kIterations, kKeyLength);
	return enc.encode(password);
}

std::vector<user> user_service::get_all_users()
{
	pqxx::transaction tx(db_connection::instance());

	std::vector<user> users;
	for (auto const &[id, username, firstname, lastname, email, active, admin] :
		tx.stream<uint32_t, std::string, std::optional<std::string>, std::optional<std::string>, std::string, bool, bool>(
			"SELECT id, username, first_name, last_name, email, active, admin FROM public.users"))
	{
		users.emplace_back(user{ id, username, firstname.value_or(""), lastname.value_or(""), email, {}, active, admin });
	}

	tx.commit();

	return users;
}

std::vector<group> user_service::get_all_groups()
{
	pqxx::transaction tx(db_connection::instance());

	std::vector<group> groups;

	for (auto const &[id, name, member] :
		tx.stream<uint32_t, std::string, std::optional<std::string>>(
			"SELECT g.id, g.name, u.username FROM public.groups g LEFT JOIN public.members m ON g.id = m.group_id LEFT JOIN public.users u ON m.user_id = u.id ORDER BY g.name"))
	{
		if (groups.empty() or groups.back().id != id)
			groups.emplace_back(group{ id, name });

		if (member)
			groups.back().members.push_back(*member);
	}

	tx.commit();

	return groups;
}

bool user_service::user_exists(const std::string &username)
{
	pqxx::transaction tx(db_connection::instance());
	auto row = tx.exec(std::format("SELECT COUNT(*) FROM public.users WHERE username = {}", tx.quote(username))).one_row();
	tx.commit();

	return row[0].as<int>() == 1;
}

// --------------------------------------------------------------------

user user_service::retrieve_user(uint32_t id)
{
	pqxx::transaction tx(db_connection::instance());
	user user{ .id = id };

	try
	{
		auto row = tx.exec(std::format("SELECT * FROM public.users WHERE id = {}", id)).one_row();
		tx.commit();

		user.username = row.at("username").as<std::string>();
		user.id = id;
		user.email = row.at("email").as<std::string>();
		user.firstname = row.at("first_name").as<std::string>("");
		user.lastname = row.at("last_name").as<std::string>("");
		user.admin = row.at("admin").as<bool>();
		user.active = row.at("active").as<bool>();

		pqxx::transaction tx2(db_connection::instance());
		for (auto const &[name] : tx2.stream<std::string>(
				 std::format("SELECT g.name FROM public.groups g LEFT JOIN public.members m ON g.id = m.group_id WHERE m.user_id = {}", user.id)))
		{
			user.groups.push_back(name);
		}
		tx2.commit();
	}
	catch (const pqxx::unexpected_rows &e)
	{
		std::throw_with_nested(unknown_user());
	}

	return user;
}

user user_service::retrieve_user(const std::string &name)
{
	pqxx::transaction tx(db_connection::instance());
	user user{ .username = name };

	try
	{
		auto row = tx.exec(std::format("SELECT * FROM public.users WHERE username = {}", tx.quote(name))).one_row();
		tx.commit();

		user.id = row.at("id").as<uint32_t>();
		user.email = row.at("email").as<std::string>();
		user.firstname = row.at("first_name").as<std::string>("");
		user.lastname = row.at("last_name").as<std::string>("");
		user.admin = row.at("admin").as<bool>();
		user.active = row.at("active").as<bool>();

		pqxx::transaction tx2(db_connection::instance());
		for (auto const &[name] : tx2.stream<std::string>(
				 std::format("SELECT g.name FROM public.groups g LEFT JOIN public.members m ON g.id = m.group_id WHERE m.user_id = {}", user.id)))
		{
			user.groups.push_back(name);
		}
		tx2.commit();
	}
	catch (const pqxx::unexpected_rows &e)
	{
		std::throw_with_nested(unknown_user());
	}

	return user;
}

user user_service::retrieve_user_by_email(const std::string &email)
{
	pqxx::transaction tx(db_connection::instance());

	user user;

	try
	{
		auto row = tx.exec(std::format("SELECT * FROM public.users WHERE email = {}", tx.quote(email))).one_row();
		tx.commit();

		user.username = row.at("username").as<std::string>();
		user.id = row.at("id").as<uint32_t>();
		user.email = row.at("email").as<std::string>();
		user.firstname = row.at("first_name").as<std::string>("");
		user.lastname = row.at("last_name").as<std::string>("");
		user.admin = row.at("admin").as<bool>();
		user.active = row.at("active").as<bool>();

		pqxx::transaction tx2(db_connection::instance());
		for (auto const &[name] : tx2.stream<std::string>(
				 std::format("SELECT g.name FROM public.groups g LEFT JOIN public.members m ON g.id = m.group_id WHERE m.user_id = {}", user.id)))
		{
			user.groups.push_back(name);
		}
		tx2.commit();
	}
	catch (const pqxx::unexpected_rows &e)
	{
		std::throw_with_nested(unknown_user());
	}

	return user;
}

uint32_t user_service::create_user(const user &user)
{
	if (not user.password or user.password->empty() or not isValidPassword(*user.password))
		throw std::runtime_error("Invalid password");

	if (not isValidUsername(user.username))
		throw std::runtime_error("Invalid username");

	if (user_exists(user.username))
		throw std::runtime_error("User already exists");

	if (not isValidEmail(user.email))
		throw std::runtime_error("Invalid e-mail address");

	auto pw = user_service::create_password_hash(*user.password);

	pqxx::transaction tx(db_connection::instance());
	auto r = tx.exec(
				   std::format("INSERT INTO public.users (username, password, email, first_name, last_name, active, admin) "
							   "VALUES({}, {}, {}, {}, {}, {}, {}) "
							   "RETURNING id",
					   tx.quote(user.username), tx.quote(pw), tx.quote(user.email),
					   tx.quote(user.firstname), tx.quote(user.lastname),
					   tx.quote(user.active), tx.quote(user.admin)))
	             .one_row();

	uint32_t id = r[0].as<uint32_t>();
	tx.commit();

	return id;
}

void user_service::update_user(uint32_t id, const user &user)
{
	pqxx::transaction tx(db_connection::instance());

	if (not user.password)
		tx.exec(
			  std::format("UPDATE public.users SET email = {}, first_name = {}, last_name = {}, active = {}, admin = {} WHERE id = {}",
				  tx.quote(user.email), tx.quote(user.firstname), tx.quote(user.lastname),
				  tx.quote(user.active), tx.quote(user.admin), id))
			.no_rows();
	else if (user.password->empty() or not isValidPassword(*user.password))
		throw std::runtime_error("Invalid password");
	else
	{
		tx.exec(
			  std::format("UPDATE public.users SET email = {}, password = {}, first_name = {}, last_name = {}, active = {}, admin = {} WHERE id = {}",
				  tx.quote(user.email), tx.quote(user_service::create_password_hash(*user.password)),
				  tx.quote(user.firstname), tx.quote(user.lastname),
				  tx.quote(user.active), tx.quote(user.admin), id))
			.no_rows();
	}

	tx.commit();
}

void user_service::delete_user(uint32_t id)
{
	pqxx::transaction tx(db_connection::instance());
	tx.exec(std::format("DELETE FROM public.users WHERE id = {}", id)).no_rows();
	tx.commit();
}

// --------------------------------------------------------------------

uint32_t user_service::create_group(const group &group)
{
	pqxx::transaction tx1(db_connection::instance());

	auto r = tx1.exec(
					std::format("INSERT INTO public.groups (name) VALUES({}) RETURNING id", tx1.quote(group.name)))
	             .one_row();

	uint32_t group_id = r[0].as<uint32_t>();
	tx1.commit();

	for (auto &m : group.members)
	{
		pqxx::transaction tx(db_connection::instance());
		tx.exec(
			  std::format("INSERT INTO public.members (group_id, user_id) "
						  "VALUES({}, (SELECT id FROM public.users WHERE username = {}))",
				  group_id, tx.quote(m)))
			.no_rows();
		tx.commit();
	}

	return group_id;
}

group user_service::retrieve_group(uint32_t id)
{
	pqxx::transaction tx(db_connection::instance());
	group group{ .id = id };

	try
	{
		auto row = tx.exec(std::format("SELECT * FROM public.groups WHERE id = {}", id)).one_row();
		tx.commit();

		group.name = row.at("name").as<std::string>();

		pqxx::transaction tx2(db_connection::instance());
		for (const auto &[member] : tx2.stream<std::string>(
				 std::format("SELECT u.username FROM public.members m JOIN public.users u ON m.user_id = u.id WHERE m.group_id = {}", id)))
		{
			group.members.push_back(member);
		}
	}
	catch (const pqxx::unexpected_rows &e)
	{
		std::throw_with_nested(unknown_group());
	}

	return group;
}

void user_service::update_group(uint32_t id, group group)
{
	auto current = retrieve_group(id);

	if (current.name != group.name)
	{
		pqxx::transaction tx(db_connection::instance());
		tx.exec(std::format("UPDATE public.groups SET name = {} WHERE id = {}", tx.quote(group.name), id)).no_rows();
		tx.commit();
	}

	if (current.members != group.members)
	{
		std::sort(group.members.begin(), group.members.end());
		std::sort(current.members.begin(), current.members.end());

		std::vector<std::string> diff;
		std::set_difference(
			group.members.begin(), group.members.end(),
			current.members.begin(), current.members.end(),
			std::back_inserter(diff));

		for (auto &member : diff)
		{
			pqxx::transaction tx(db_connection::instance());
			tx.exec(
				  std::format("INSERT INTO public.members (group_id, user_id) "
							  "VALUES({}, (SELECT id FROM public.users WHERE username = {}))",
					  id, tx.quote(member)))
				.no_rows();
			tx.commit();
		}

		diff.clear();

		std::set_difference(
			current.members.begin(), current.members.end(),
			group.members.begin(), group.members.end(),
			std::back_inserter(diff));

		for (auto &member : diff)
		{
			pqxx::transaction tx(db_connection::instance());
			tx.exec(
				  std::format("DELETE FROM public.members WHERE group_id = {} AND user_id = (SELECT id FROM public.users WHERE username = {})",
					  tx.quote(id), tx.quote(member)))
				.no_rows();
			tx.commit();
		}
	}
}

void user_service::delete_group(uint32_t id)
{
	pqxx::transaction tx(db_connection::instance());
	tx.exec(std::format("DELETE FROM public.groups WHERE id = {}", id)).no_rows();
	tx.commit();
}

// --------------------------------------------------------------------

bool user_service::isValidUsername(const std::string &name)
{
	std::regex rx("^[-a-z0-9_.]{4,30}$", std::regex::icase);
	return std::regex_match(name, rx);
}

bool user_service::isValidPassword(const std::string &password)
{
	// calculate the password entropy, should be 50 or more

	bool lowerSeen = false, upperSeen = false, digitSeen = false, symbolSeen = false;

	for (auto ch : password)
	{
		if (std::islower(ch))
			lowerSeen = true;
		else if (std::isupper(ch))
			upperSeen = true;
		else if (std::isdigit(ch))
			digitSeen = true;
		else if (std::ranges::find(kSymbols, ch) != kSymbols.end())
			symbolSeen = true;
		else if (std::isspace(ch))
			return false;
	}

	size_t poolSize = 0;
	if (lowerSeen)
		poolSize += 26;
	if (upperSeen)
		poolSize += 26;
	if (digitSeen)
		poolSize += 10;
	if (symbolSeen)
		poolSize += kSymbols.size();

	double entropy = std::log2(poolSize) * password.length();

	return entropy > kMinimalPasswordEntropy;
}

bool user_service::isValidEmail(const std::string &email)
{
	std::regex rx(R"((?:[a-z0-9!#$%&'*+/=?^_`{|}~-]+(?:\.[a-z0-9!#$%&'*+/=?^_`{|}~-]+)*|"(?:[\x01-\x08\x0b\x0c\x0e-\x1f\x21\x23-\x5b\x5d-\x7f]|\\[\x01-\x09\x0b\x0c\x0e-\x7f])*")@(?:(?:[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\.)+[a-z0-9](?:[a-z0-9-]*[a-z0-9])?|\[(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?|[a-z0-9-]*[a-z0-9]:(?:[\x01-\x08\x0b\x0c\x0e-\x1f\x21-\x5a\x53-\x7f]|\\[\x01-\x09\x0b\x0c\x0e-\x7f])+)\]))", std::regex::icase);
	return std::regex_match(email, rx);
}

bool user_service::isExistingEmail(const std::string &email)
{
	pqxx::transaction tx0(db_connection::instance());

	auto v = tx0.query_value<int>(std::format("SELECT COUNT(*) FROM public.users WHERE email = {}", tx0.quote(email)));
	tx0.commit();

	return v == 1;
}

std::string user_service::generate_password()
{
	const bool
		includeDigits = true,
		includeSymbols = true,
		includeCapitals = true,
		noAmbiguous = true;
	const int length = 10;

	std::random_device rng;

	std::string result;

	std::set<std::string> kAmbiguous{ "B", "8", "G", "6", "I", "1", "l", "0", "O", "Q", "D", "S", "5", "Z", "2" };

	std::vector<std::string> vowels{ "a", "ae", "ah", "ai", "e", "ee", "ei", "i", "ie", "o", "oh", "oo", "u" };
	std::vector<std::string> consonants{ "b", "c", "ch", "d", "f", "g", "gh", "h", "j", "k", "l", "m", "n", "ng", "p", "ph", "qu", "r", "s", "sh", "t", "th", "v", "w", "x", "y", "z" };

	bool vowel = rng();
	bool wasVowel = false, hasDigits = false, hasSymbols = false, hasCapitals = false;

	for (;;)
	{
		if (result.length() >= length)
		{
			if (result.length() > length or
				includeDigits != hasDigits or
				includeSymbols != hasSymbols or
				includeCapitals != hasCapitals)
			{
				result.clear();
				hasDigits = hasSymbols = hasCapitals = false;
				continue;
			}

			break;
		}

		std::string s;
		if (vowel)
		{
			do
				s = vowels[rng() % vowels.size()];
			while (wasVowel and s.length() > 1);
		}
		else
			s = consonants[rng() % consonants.size()];

		if (s.length() + result.length() > length)
			continue;

		if (noAmbiguous and kAmbiguous.count(s))
			continue;

		if (includeCapitals and (result.length() == s.length() or vowel == false) and (rng() % 10) < 2)
		{
			for (auto &ch : s)
				ch = std::toupper(ch);
			hasCapitals = true;
		}
		result += s;

		if (vowel and (wasVowel or s.length() > 1 or (rng() % 10) > 3))
		{
			vowel = false;
			wasVowel = true;
		}
		else
		{
			wasVowel = vowel;
			vowel = true;
		}

		if (hasDigits == false and includeDigits and (rng() % 10) < 3)
		{
			std::string ch;
			do
				ch = (rng() % 10) + '0';
			while (noAmbiguous and kAmbiguous.count(ch));

			result += ch;
			hasDigits = true;
		}
		else if (hasSymbols == false and includeSymbols and (rng() % 10) < 2)
		{
			std::vector<char> kSymbols{
				'!',
				'"',
				'#',
				'$',
				'%',
				'&',
				'\'',
				'(',
				')',
				'*',
				'+',
				',',
				'-',
				'.',
				'/',
				':',
				';',
				'<',
				'=',
				'>',
				'?',
				'@',
				'[',
				'\\',
				']',
				'^',
				'_',
				'`',
				'{',
				'|',
				'}',
				'~',
			};

			result += kSymbols[rng() % kSymbols.size()];
			hasSymbols = true;
		}
	}

	return result;
}

zeep::http::reply user_service::reset_password(const user &user)
{
	auto now = std::chrono::system_clock::now();
	auto &config = mcfp::config::instance();

	reset_request_entry reset_request{
		.valid_until = now + std::chrono::minutes(15),
		.username = user.username,
		.secret = zeep::encode_base64url(zeep::random_hash())
	};

	{
		std::scoped_lock lock(m_reset_mutex);

		// Clean up old requests first, and all older outstanding requests
		std::erase_if(m_reset_requests, [now, username = user.username](const reset_request_entry &e)
			{ return e.valid_until < now or e.username == username; });
	}

	std::string from = config.get_optional("smtp-from").value_or("phenosaurus@nki.nl");

	mailio::message msg;
	msg.add_from(mailio::mail_address("Phenosaurus User Management Service", from));
	msg.add_recipient(mailio::mail_address("Phenosaurus user", user.email));
	msg.subject("Request password reset for Phenosaurus");

	std::ostringstream content;

	mrsrc::istream is("reset-password-mail.txt");

	std::string line;
	while (std::getline(is, line))
	{
		auto i = line.find("^1");
		if (i != std::string::npos)
			line.replace(i, 2, std::format("{}/reset-password?token={}&user={}",
			config.get_optional("context").value_or("https://phenosaurus.rhpc.nki.nl"),
			reset_request.secret, user.username));
		content << line << '\n';
	}

	msg.content(content.str());
	msg.content_type(mailio::mime::media_type_t::TEXT, "plain", "utf-8");
	msg.content_transfer_encoding(mailio::mime::content_transfer_encoding_t::BINARY);

	std::string smtp_user, smtp_password;

	if (config.has("smtp-user"))
		smtp_user = config.get("smtp-user");

	if (config.has("smtp-password"))
		smtp_password = config.get("smtp-password");

	auto smtp_host = config.get("smtp-server");
	auto smtp_port = config.get<uint16_t>("smtp-port");

	mailio::smtp conn(smtp_host, smtp_port);
	conn.authenticate(smtp_user, smtp_password,
		smtp_user.empty() ? mailio::smtp::auth_method_t::NONE : mailio::smtp::auth_method_t::LOGIN);
	conn.submit(msg);

	{
		std::scoped_lock lock(m_reset_mutex);
		m_reset_requests.emplace_back(reset_request);
	}

	zeep::log_manager::error_log()->debug("E-mail with password reset link sent to user {}", user.username);

	return zeep::http::reply::redirect("/");
}

user user_service::retrieve_user_for_password_request_token(const std::string &token, const std::string &username)
{
	auto now = std::chrono::system_clock::now();

	std::scoped_lock lock(m_reset_mutex);

	// Clean up old requests first
	std::erase_if(m_reset_requests, [now](const reset_request_entry &e)
		{ return e.valid_until < now; });

	for (auto &req : m_reset_requests)
	{
		if (req.secret == token and req.username == username)
		{
			std::erase_if(m_reset_requests, [username](const reset_request_entry &e)
				{ return e.username == username; });

			m_reset_mutex.unlock();

			return retrieve_user(username);
		}
	}

	throw user_service_error("Invalid password reset request, please try again");
}

// --------------------------------------------------------------------

user_service_controller::user_service_controller()
	: zeep::http::login_controller()
{
	map_get("reset-password", &user_service_controller::get_reset_pw, "token", "user");
	map_post("reset-password", &user_service_controller::post_reset_pw, "username", "email");
	map_post("reset-change-password", &user_service_controller::post_reset_change_pw,
		"token", "username", "new-password", "new-password-2");

	map_get("change-password", &user_service_controller::get_change_pw);
	map_post("change-password", &user_service_controller::post_change_pw, "old-password", "new-password", "new-password-2");

	map_get("update-info", &user_service_controller::get_update_info);
	map_post("update-info", &user_service_controller::post_update_info, "firstname", "lastname", "email");
}

zeem::document user_service_controller::load_login_form(const zeep::http::request &req) const
{
	auto uri = get_prefixless_path(req);

	zeep::http::scope scope(m_server, req);

	scope.put("baseuri", uri.string());
	scope.put("dialog", "login");

	auto &tp = m_server->get_template_processor();

	zeem::document doc;
	doc.set_preserve_cdata(true);

	tp.load_template("index", doc);
	tp.process_tags(doc.child(), scope);

	return doc;
}

zeep::http::reply user_service_controller::get_reset_pw(const zeep::http::scope &scope, std::optional<std::string> token, std::optional<std::string> user)
{
	zeep::http::scope sub(scope);

	if (token)
	{
		sub.put("dialog", "reset-change");
		sub.put("token", *token);
		if (user)
			sub.put("username", *user);
		return get_template_processor().create_reply_from_template("index", sub);
	}

	sub.put("dialog", "reset");
	return get_template_processor().create_reply_from_template("index", sub);
}

zeep::http::reply user_service_controller::post_reset_pw(const zeep::http::scope &scope, const std::string &username, const std::string &email)
{
	zeep::log_manager::error_log()->info("Requesting reset password for user {}", username);

	auto &userService = user_service::instance();

	try
	{
		if (userService.isExistingEmail(email))
		{
			auto user = userService.retrieve_user_by_email(email);
			if (user.username == username)
				return userService.reset_password(user);
			else
				zeep::log_manager::error_log()->info("Request failed for {}, e-mail is not valid", username);
		}
	}
	catch (const std::exception &ex)
	{
		zeep::log_manager::error_log()->info("Error in post reset password for {}: {}", username, ex.what());

		zeep::http::scope sub(scope);
		zeep::el::object msg{
			{ "head", "Failed to reset password" },
			{"description", "Resetting the password failed, please retry or contact the adminstrator if the error persists" }
		};
		sub.put("error", std::move(msg));
		return get_template_processor().create_reply_from_template("error", sub);
	}

	return zeep::http::reply::redirect("/");
}

zeep::http::reply user_service_controller::post_reset_change_pw(const zeep::http::scope &scope, const std::string &token,
	const std::string &username, const std::string &newPassword, const std::string &newPassword2)
{
	try
	{
		zeep::log_manager::error_log()->info("Attempt to reset password for user {}", username);

		auto &userService = user_service::instance();

		bool newPWValid = user_service::isValidPassword(newPassword), newPWValid2 = newPassword == newPassword2;

		if (newPWValid and newPWValid2)
		{
			auto user = userService.retrieve_user_for_password_request_token(token, username);

			user.password = newPassword;
			userService.update_user(user.id, user);

			zeep::log_manager::error_log()->debug("Password reset for user {}", username);

			auto reply = zeep::http::reply::redirect("/");
			get_server()->get_security_context().add_authorization_headers(reply, userService.load_user(username));
			return reply;
		}

		auto &req = scope.get_request();
		zeep::http::scope sub(scope);
		auto uri = get_prefixless_path(req);

		sub.put("baseuri", uri.string());
		sub.put("dialog", "reset-change");
		sub.put("token", token);
		sub.put("username", username);

		auto &tp = m_server->get_template_processor();

		zeem::document doc;
		doc.set_preserve_cdata(true);

		tp.load_template("index", doc);
		tp.process_tags(doc.child(), sub);

		for (auto csrf_attr : doc.find("//input[@name='_csrf']"))
			csrf_attr->set_attribute("value", req.get_cookie("csrf-token"));

		auto new_pw_field = doc.find_first("//input[@name='new-password']");
		if (not newPWValid)
			new_pw_field->set_attribute("class", new_pw_field->get_attribute("class") + " is-invalid");

		auto new_pw_field2 = doc.find_first("//input[@name='new-password-2']");
		if (not newPWValid2)
			new_pw_field2->set_attribute("class", new_pw_field2->get_attribute("class") + " is-invalid");

		for (auto i_uri : doc.find("//input[@name='uri']"))
			i_uri->set_attribute("value", uri.string());

		auto rep = zeep::http::reply::stock_reply(zeep::http::status_type::internal_server_error);
		rep.set_content(doc);
		return rep;
	}
	catch (const user_service_error &ex)
	{
		zeep::log_manager::error_log()->info("Resetting password for {} failed: {}", username, ex.what());

		zeep::http::scope sub(scope);

		zeep::el::object error{
			{ "head", "Error processing data" },
			{ "description", ex.what() }
		};

		sub.put("error", error);

		return get_template_processor().create_reply_from_template("error", sub);
	}
}

zeep::http::reply user_service_controller::get_change_pw(const zeep::http::scope &scope)
{
	zeep::http::scope sub(scope);
	sub.put("dialog", "change");
	return get_template_processor().create_reply_from_template("index", sub);
}

zeep::http::reply user_service_controller::post_change_pw(const zeep::http::scope &scope,
	const std::string &oldPassword, const std::string &newPassword, const std::string &newPassword2)
{
	auto &userService = user_service::instance();

	bool oldPWValid = false, newPWValid = user_service::isValidPassword(newPassword), newPWValid2 = newPassword == newPassword2;

	auto user = userService.retrieve_user(scope.get_credentials()["username"].get<std::string>());
	oldPWValid = m_server->get_security_context().verify_username_password(user.username, oldPassword);

	if (oldPWValid and newPWValid and newPWValid2)
	{
		zeep::log_manager::error_log()->info("Password changed for user {}", user.username);

		user.password = newPassword;
		userService.update_user(user.id, user);

		return create_redirect_for_request(scope.get_request());
	}

	auto &req = scope.get_request();
	zeep::http::scope sub(scope);
	auto uri = get_prefixless_path(req);

	sub.put("baseuri", uri.string());
	sub.put("dialog", "change");

	auto &tp = m_server->get_template_processor();

	zeem::document doc;
	doc.set_preserve_cdata(true);

	tp.load_template("index", doc);
	tp.process_tags(doc.child(), sub);

	for (auto csrf_attr : doc.find("//input[@name='_csrf']"))
		csrf_attr->set_attribute("value", req.get_cookie("csrf-token"));

	auto old_pw_field = doc.find_first("//input[@name='old-password']");
	if (not oldPWValid)
		old_pw_field->set_attribute("class", old_pw_field->get_attribute("class") + " is-invalid");

	auto new_pw_field = doc.find_first("//input[@name='new-password']");
	if (not newPWValid)
		new_pw_field->set_attribute("class", new_pw_field->get_attribute("class") + " is-invalid");

	auto new_pw_field2 = doc.find_first("//input[@name='new-password-2']");
	if (not newPWValid2)
		new_pw_field2->set_attribute("class", new_pw_field2->get_attribute("class") + " is-invalid");

	for (auto i_uri : doc.find("//input[@name='uri']"))
		i_uri->set_attribute("value", uri.string());

	auto rep = zeep::http::reply::stock_reply(zeep::http::status_type::internal_server_error);
	rep.set_content(doc);
	return rep;
}

zeep::http::reply user_service_controller::get_update_info(const zeep::http::scope &scope)
{
	auto &userService = user_service::instance();
	auto user = userService.retrieve_user(scope.get_credentials()["username"].get<std::string>());

	zeep::http::scope sub(scope);
	sub.put("dialog", "update");

	sub.put("firstname", user.firstname);
	sub.put("lastname", user.lastname);
	sub.put("email", user.email);
	sub.put("admin", user.admin);
	sub.put("groups", zeep::el::object(user.groups));

	sub.put("email", user.email);
	return get_template_processor().create_reply_from_template("index", sub);
}

zeep::http::reply user_service_controller::post_update_info(const zeep::http::scope &scope,
	const std::string &firstname, const std::string &lastname, const std::string &email)
{
	auto &userService = user_service::instance();
	auto user = userService.retrieve_user(scope.get_credentials()["username"].get<std::string>());

	bool emailValid = userService.isValidEmail(email);

	if (emailValid)
	{
		user.firstname = firstname;
		user.lastname = lastname;
		user.email = email;
		user.password.reset();

		userService.update_user(user.id, user);

		return create_redirect_for_request(scope.get_request());
	}

	auto &req = scope.get_request();
	zeep::http::scope sub(scope);
	auto uri = get_prefixless_path(req);

	sub.put("baseuri", uri.string());
	sub.put("dialog", "update");

	auto &tp = m_server->get_template_processor();

	zeem::document doc;
	doc.set_preserve_cdata(true);

	tp.load_template("index", doc);
	tp.process_tags(doc.child(), sub);

	for (auto csrf_attr : doc.find("//input[@name='_csrf']"))
		csrf_attr->set_attribute("value", req.get_cookie("csrf-token"));

	auto emailFld = doc.find_first("//input[@name='email']");
	emailFld->set_attribute("value", email);
	if (not emailValid)
		emailFld->set_attribute("class", emailFld->get_attribute("class") + " is-invalid");

	for (auto i_uri : doc.find("//input[@name='uri']"))
		i_uri->set_attribute("value", uri.string());

	auto rep = zeep::http::reply::stock_reply(zeep::http::status_type::internal_server_error);
	rep.set_content(doc);
	return rep;
}

// --------------------------------------------------------------------

user_admin_controller::user_admin_controller()
	: zeep::http::html_controller("/admin")
{
	map_get("users", &user_admin_controller::handle_user_admin);
	map_get("groups", &user_admin_controller::handle_group_admin);

	map_post_request("user", &user_admin_controller::create_user, "user");
	map_get_request("user/{id}", &user_admin_controller::retrieve_user, "id");
	map_put_request("user/{id}", &user_admin_controller::update_user, "id", "user");
	map_delete_request("user/{id}", &user_admin_controller::delete_user, "id");

	map_post_request("group", &user_admin_controller::create_group, "group");
	map_get_request("group/{id}", &user_admin_controller::retrieve_group, "id");
	map_put_request("group/{id}", &user_admin_controller::update_group, "id", "group");
	map_delete_request("group/{id}", &user_admin_controller::delete_group, "id");
}

zeep::http::reply user_admin_controller::handle_user_admin(const zeep::http::scope &scope)
{
	zeep::http::scope sub(scope);

	sub.put("users", zeep::el::to_object(user_service::instance().get_all_users()));

	return get_template_processor().create_reply_from_template("admin-users.html", sub);
}

zeep::http::reply user_admin_controller::handle_group_admin(const zeep::http::scope &scope)
{
	zeep::http::scope sub(scope);

	sub.put("users", zeep::el::to_object(user_service::instance().get_all_users()));
	sub.put("groups", zeep::el::to_object(user_service::instance().get_all_groups()));

	return get_template_processor().create_reply_from_template("admin-groups.html", sub);
}

uint32_t user_admin_controller::create_user(const user &user)
{
	return user_service::instance().create_user(user);
}

user user_admin_controller::retrieve_user(uint32_t id)
{
	return user_service::instance().retrieve_user(id);
}

void user_admin_controller::update_user(uint32_t id, const user &user)
{
	user_service::instance().update_user(id, user);
}

void user_admin_controller::delete_user(uint32_t id)
{
	user_service::instance().delete_user(id);
}

uint32_t user_admin_controller::create_group(const group &group)
{
	return user_service::instance().create_group(group);
}

group user_admin_controller::retrieve_group(uint32_t id)
{
	return user_service::instance().retrieve_group(id);
}

void user_admin_controller::update_group(uint32_t id, const group &group)
{
	user_service::instance().update_group(id, group);
}

void user_admin_controller::delete_group(uint32_t id)
{
	user_service::instance().delete_group(id);
}

// --------------------------------------------------------------------

int passwd_main(int argc, char *const argv[])
{
	load_and_init_config(
		R"(usage: screen-analyzer passwd [options] <username>)",
		mcfp::make_option<std::string>("db-host", "Database host"),
		mcfp::make_option<std::string>("db-port", "Database port"),
		mcfp::make_option<std::string>("db-dbname", "Database name"),
		mcfp::make_option<std::string>("db-user", "Database user name"),
		mcfp::make_option<std::string>("db-password", "Database password"),
		mcfp::make_option<std::string>("smtp-server", "SMTP server address for sending out new passwords"),
		mcfp::make_option<uint16_t>("smtp-port", "SMTP server port for sending out new passwords"),
		mcfp::make_option<std::string>("smtp-user", "SMTP server user name for sending out new passwords"),
		mcfp::make_option<std::string>("smtp-password", "SMTP server password name for sending out new passwords"));

	auto &config = mcfp::config::instance();
	parse_argv(argc, argv, config);

	if (config.operands().size() != 1)
	{
		std::cerr << "Missing argument (username)\n"
				  << config;
		exit(1);
	}

	// --------------------------------------------------------------------

	std::string username = config.operands().front();
	if (not user_service::isValidUsername(username))
		throw std::runtime_error("Not a valid username");

	// --------------------------------------------------------------------

	std::vector<std::string> vConn;
	for (std::string opt : { "db-host", "db-port", "db-dbname", "db-user", "db-password" })
	{
		if (config.count(opt) == 0)
			continue;

		vConn.push_back(opt.substr(3) + "=" + config.get(opt));
	}

	db_connection::init(zeep::join(vConn, " "));

	// --------------------------------------------------------------------

	user_service::init();
	auto &user_service = user_service::instance();

	// --------------------------------------------------------------------

	if (user_service.user_exists(username))
	{
		auto user = user_service.retrieve_user(username);
		user.password = askPassword("");
		user_service.update_user(user.id, user);
	}
	else if (zeep::iequals(ask("\nUser unknown, add as new? [y/N]", "n"), "y"))
	{
		std::cout << "adding new user\n";

		user user{ .username = username };
		user.firstname = ask("First name of user");
		user.lastname = ask("Last name of user");

		while (not user_service::isValidEmail(user.email))
		{
			if (not user.email.empty())
				std::cerr << "Invalid e-mail address\n";
			user.email = ask("E-mail address");
		}

		user.password = askPassword("");

		user.active = zeep::iequals(ask("User is active [Y/n]", "y"), "y");
		user.admin = zeep::iequals(ask("User is administrator [y/N]", "n"), "y");

		user_service.create_user(user);
	}

	return 0;
}