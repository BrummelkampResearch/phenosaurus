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

#pragma once

#include "screen-data.hpp"

#include <list>
#include <zeep/http/html-controller.hpp>
#include <zeep/http/security.hpp>

// --------------------------------------------------------------------

class screen_data_cache
{
  public:
	screen_data_cache(ScreenType type, const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd);

	virtual ~screen_data_cache();

	[[nodiscard]] bool is_for(ScreenType type, const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd) const
	{
		return m_type == type and m_assembly == assembly and m_trim_length == trim_length and
		       m_transcript_selection == transcript_selection and
		       m_mode == mode and m_cutOverlap == cutOverlap and m_geneStart == geneStart and m_geneEnd == geneEnd;
	}

	[[nodiscard]] bool is_up_to_date() const;

	[[nodiscard]] virtual std::filesystem::path get_cache_file_path(const std::string &screen_name) const = 0;
	[[nodiscard]] virtual bool contains_data_for_screen(const std::string &screen) const = 0;

	[[nodiscard]] const std::vector<Transcript> &get_transcripts() const { return m_transcripts; }

  protected:
	struct cached_screen
	{
		std::string name;
		bool filled = false;
		bool ignore = false;
		uint8_t file_count = 0;
		uint32_t data_offset = 0;
		uint32_t replicate_offset = 0;
	};

	ScreenType m_type;
	std::string m_assembly;
	short m_trim_length;
	std::string m_transcript_selection;
	Mode m_mode;
	bool m_cutOverlap;
	std::string m_geneStart;
	std::string m_geneEnd;
	std::vector<Transcript> m_transcripts;
	std::vector<cached_screen> m_screens;
};

struct ip_data_point
{
	std::string gene;
	float pv;
	float fcpv;
	float mi;
	int low;
	int high;
	std::optional<int> rank;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("gene", gene)
		   & zeem::name_value_pair("pv", pv)
		   & zeem::name_value_pair("fcpv", fcpv)
		   & zeem::name_value_pair("mi", mi)
		   & zeem::name_value_pair("low", low)
		   & zeem::name_value_pair("high", high)
		   & zeem::name_value_pair("rank", rank);
		// clang-format on
	}
};

struct gene_uniqueness
{
	std::string gene;
	int colour;
	size_t count;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("gene", gene)
		   & zeem::name_value_pair("colour", colour)
		   & zeem::name_value_pair("count", count);
		// clang-format on
	}
};

struct ip_gene_finder_data_point
{
	std::string screen;
	float mi;
	float fcpv;
	int insertions;
	int replicate;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("screen", screen)
		   & zeem::name_value_pair("mi", mi)
		   & zeem::name_value_pair("fcpv", fcpv)
		   & zeem::name_value_pair("insertions", insertions)
		   & zeem::name_value_pair("replicate", replicate);
		// clang-format on
	}
};

struct similar_data_point
{
	std::string gene;
	float distance;
	float zscore;
	bool anti;

	bool operator<(const similar_data_point &h) const { return distance < h.distance; }

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("gene", gene)
		   & zeem::name_value_pair("distance", distance)
		   & zeem::name_value_pair("zscore", zscore)
		   & zeem::name_value_pair("anti", anti);
		// clang-format on
	}
};

struct cluster
{
	std::vector<std::string> genes;
	float variance;

	bool operator<(const cluster &c) const { return genes.size() > c.genes.size(); }

	template <typename Archive>
	void serialize(Archive &ar, unsigned long version)
	{
		// clang-format off
		ar & zeem::name_value_pair("genes", genes)
		   & zeem::name_value_pair("variance", variance);
		// clang-format on
	}
};

// --------------------------------------------------------------------

class ip_screen_data_cache : public screen_data_cache
{
  public:
	ip_screen_data_cache(ScreenType type, const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd,
		Direction direction);

	ip_screen_data_cache(const std::vector<screen_info> &screens,
		ScreenType type, const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd,
		Direction direction);

	~ip_screen_data_cache();

	bool is_for(ScreenType type, std::string &assembly, short trim_length, const std::string &transcript_selection, Mode mode,
		bool cutOverlap, const std::string &geneStart, const std::string &geneEnd,
		Direction direction) const
	{
		return screen_data_cache::is_for(type, assembly, trim_length, transcript_selection, mode, cutOverlap, geneStart, geneEnd) and m_direction == direction;
	}

	[[nodiscard]] bool contains_data_for_screen(const std::string &screen) const override
	{
		auto si = std::find_if(m_screens.begin(), m_screens.end(), [screen](auto &si)
			{ return si.name == screen; });
		return si != m_screens.end();
	}

	std::vector<ip_data_point> data_points(const std::string &screen);
	std::vector<gene_uniqueness> uniqueness(const std::string &screen, float pvCutOff, bool singlesided);

	std::vector<ip_gene_finder_data_point> find_gene(const std::string &gene, const std::set<std::string> &allowedScreens);
	std::vector<similar_data_point> find_similar(const std::string &gene, float pvCutOff, float zscoreCutOff);
	std::vector<cluster> find_clusters(float pvCutOff, size_t minPts, float eps, size_t NNs);

	[[nodiscard]] virtual std::filesystem::path get_cache_file_path(const std::string &screen_name) const override;

  private:
	struct data_point
	{
		float pv;
		float fcpv;
		float mi;
		uint32_t low;
		uint32_t high;
	};

	// size_t index(size_t screen_nr, size_t transcript) const;

	Direction m_direction;
	data_point *m_data;
};

// --------------------------------------------------------------------

struct sl_data_replicate
{
	float binom_fdr;
	std::array<float, 4> ref_pv;
	uint32_t sense, antisense;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("binom_fdr", binom_fdr)
		   & zeem::name_value_pair("ref_pv", ref_pv)
		   & zeem::name_value_pair("sense", sense)
		   & zeem::name_value_pair("antisense", antisense);
		// clang-format on
	}
};

struct sl_data_point
{
	std::string gene;
	float oddsRatio;
	float controlBinom;
	float controlSenseRatio;
	float senseRatio;
	bool consistent;
	std::vector<sl_data_replicate> replicates;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("gene", gene)
		   & zeem::name_value_pair("odds_ratio", oddsRatio)
		   & zeem::name_value_pair("sense_ratio", senseRatio)
		   & zeem::name_value_pair("control_binom", controlBinom)
		   & zeem::name_value_pair("control_sense_ratio", controlSenseRatio)
		   & zeem::name_value_pair("consistent", consistent)
		   & zeem::name_value_pair("replicate", replicates);
		// clang-format on
	}
};

// --------------------------------------------------------------------

struct sl_gene_finder_data_point
{
	std::string screen;
	float senseRatio;
	std::vector<float> senseRatioPerReplicate;
	bool consistent;
	float oddsRatio;

	template <typename Archive>
	void serialize(Archive &ar, unsigned long)
	{
		// clang-format off
		ar & zeem::name_value_pair("screen", screen)
		   & zeem::name_value_pair("sense_ratio", senseRatio)
		   & zeem::name_value_pair("sense_ratio_list", senseRatioPerReplicate)
		   & zeem::name_value_pair("odds_ratio", oddsRatio)
		   & zeem::name_value_pair("consistent", consistent);
		// clang-format on
	}
};

// --------------------------------------------------------------------

class sl_screen_data_cache : public screen_data_cache
{
  public:
	sl_screen_data_cache(const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd, bool normalizeCounts);

	~sl_screen_data_cache();

	[[nodiscard]] bool contains_data_for_screen(const std::string &screen) const override
	{
		auto si = std::find_if(m_screens.begin(), m_screens.end(), [screen](auto &si)
			{ return si.name == screen; });
		return si != m_screens.end();
	}

	std::vector<sl_data_point> data_points(const std::string &screen);
	// std::vector<gene_uniqueness> uniqueness(const std::string& screen, float pvCutOff);

	std::vector<sl_gene_finder_data_point> find_gene(const std::string &gene, const std::set<std::string> &allowedScreens);
	// std::vector<similar_data_point> find_similar(const std::string& gene, float pvCutOff, float zscoreCutOff);
	// std::vector<cluster> find_clusters(float pvCutOff, size_t minPts, float eps, size_t NNs);

	[[nodiscard]] virtual std::filesystem::path get_cache_file_path(const std::string &screen_name) const override;

	[[nodiscard]] bool is_for(ScreenType type, const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd, bool normalize_counts) const
	{
		return screen_data_cache::is_for(type, assembly, trim_length, transcript_selection, mode, cutOverlap, geneStart, geneEnd) and m_normalize_counts == normalize_counts;
	}

  private:
	struct data_point
	{
		float odds_ratio;
		float control_binom;
	};

	struct data_point_replicate
	{
		float binom_fdr;
		uint32_t sense, antisense;
		float pv[4];
	};

	data_point *m_data;
	data_point_replicate *m_replicate_data;
	bool m_normalize_counts = true;
};

// --------------------------------------------------------------------

struct user;

class screen_service
{
  public:
	static void init(const std::string &screen_data_dir, const std::string &transcripts_dir, bool is_public);

	[[nodiscard]] static screen_service &instance();

	[[nodiscard]] const std::filesystem::path &get_screen_data_dir() const { return m_screen_data_dir; }
	[[nodiscard]] const std::filesystem::path &get_transcripts_dir() const { return m_transcripts_dir; }

	[[nodiscard]] std::vector<screen_info> get_all_screens() const;
	[[nodiscard]] std::vector<screen_info> get_all_screens_for_type(ScreenType type) const;
	[[nodiscard]] std::vector<screen_info> get_all_screens_for_user(const std::string &user) const;
	[[nodiscard]] std::vector<screen_info> get_all_screens_for_user_and_type(const std::string &user, ScreenType type) const;
	[[nodiscard]] std::vector<screen_info> get_all_public_screens_for_type(ScreenType type) const;

	// return list of allowed screens based on user info (name, groups)
	[[nodiscard]] std::set<std::string> get_allowed_screens_for_user(const user &user) const;

	[[nodiscard]] bool exists(const std::string &name) const noexcept;
	[[nodiscard]] static bool is_valid_name(const std::string &name);

	[[nodiscard]] screen_info retrieve_screen(const std::string &name) const;
	/// Returns true if the credentials belong to the screen owner or an admin.
	[[nodiscard]] bool is_owner(const std::string &name, const zeep::el::object &credentials) const;
	[[nodiscard]] bool is_allowed(const std::string &screenname, const zeep::el::object &credentials) const;

	[[nodiscard]] screen_description get_description(const std::string &name, const std::string &assembly, short trim_length) const;
	[[nodiscard]] uint32_t count_insertions(const std::string &name, const std::string &assembly, short trim_length, const std::string &file) const;

	[[nodiscard]] std::unique_ptr<ScreenData> create_screen(const screen_info &screen);
	void update_screen(const std::string &name, const screen_info &screen);
	void delete_screen(const std::string &name);

	// refresh manifest
	void refresh_manifest(const std::string &name);
	void refresh_manifest_all();

	template <typename ScreenDataType>
	[[nodiscard]] std::unique_ptr<ScreenDataType> load_screen(const std::string &screen)
	{
		return std::make_unique<ScreenDataType>(m_screen_data_dir / screen);
	}

	[[nodiscard]] std::shared_ptr<ip_screen_data_cache> get_screen_data(ScreenType type,
		const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd,
		Direction direction);

	[[nodiscard]] std::shared_ptr<sl_screen_data_cache> get_screen_data(
		const std::string &assembly, short trim_length, const std::string &transcript_selection,
		Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd,
		bool normalizeCounts);

	// std::vector<ip_data_point> get_data_points(const ScreenType type, const std::string &screen, const std::string &assembly, short trim_length, const std::string &transcript_selection,
	// 	Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd, Direction direction);

	// std::vector<sl_data_point> get_data_points(const std::string &screen, std::string control, const std::string &assembly, short trim_length, const std::string &transcript_selection,
	// 	Mode mode, bool cutOverlap, const std::string &geneStart, const std::string &geneEnd);

	void screen_mapped(const std::unique_ptr<ScreenData> &screen);

	// configurable transcripts
	[[nodiscard]] std::vector<std::string> get_all_transcripts() const;

  private:
	screen_service(const std::string &screen_data_dir, const std::string &transcripts_dir,
		bool is_public);

	std::filesystem::path m_screen_data_dir, m_transcripts_dir;
	std::mutex m_mutex;
	std::list<std::shared_ptr<ip_screen_data_cache>> m_ip_data_cache;
	std::list<std::shared_ptr<sl_screen_data_cache>> m_sl_data_cache;

	static std::unique_ptr<screen_service> s_instance;

	bool m_is_public;
};

template <>
inline std::unique_ptr<ScreenData> screen_service::load_screen<ScreenData>(const std::string &screen)
{
	return ScreenData::load(m_screen_data_dir / screen);
}

// --------------------------------------------------------------------

class screen_controller : public zeep::http::html_controller
{
  public:
	screen_controller();

	zeep::http::reply handle_screen_user(const zeep::http::scope &scope);
	zeep::http::reply handle_create_screen_user(const zeep::http::scope &scope);
	zeep::http::reply handle_edit_screen_user(const zeep::http::scope &scope);
	zeep::http::reply handle_screen_table(const zeep::http::scope &scope);

	std::string create_screen(const screen_info &screen);
	screen_info retrieve_screen(const zeep::http::scope &scope, const std::string &name);
	void update_screen(const zeep::http::scope &scope, const std::string &name, const screen_info &screen);
	void delete_screen(const zeep::http::scope &scope, const std::string &name);

	bool validateFastQFile(const std::string &filename);
	bool validateScreenName(const std::string &name);

	void map_screen(const zeep::http::scope &scope, const std::string &screen, const std::string &assembly);
};
