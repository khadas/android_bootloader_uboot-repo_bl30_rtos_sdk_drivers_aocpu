/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <FreeRTOS.h>
#include "eth.h"
#include "pack_manager.h"
#include "ipv4.h"
#include "mdns_offload.h"

#if defined(STATISTICAL_TIME_PROCESS_FRAME) || \
	defined(STATISTICAL_TIME_WAKEUP) || \
	defined(STATISTICAL_TIME_RX_FRAME)
#include "timer_source.h"
#endif

#ifdef STATISTICAL_TIME_PROCESS_FRAME
static u32 t1, t2, t3, t4, t5, t6;
#endif

#ifdef STATISTICAL_TIME_RX_FRAME
static u32 ts, td, nsec, msec;
#endif

#ifdef STATISTICAL_TIME_WAKEUP
static u32 wake_up_t1, wake_up_t2;
#endif

#ifdef MDNS_IPV6
static u8 ipv6_ip_src_addr[IPV6_ADDR_LEN];
#endif

struct mdns_offload_tag mdns_offload;
static struct mdns_offload_tag *mdns_env = &mdns_offload;
static u8 mac_src_addr[MAC_ADDR_LEN];
static u8 ipv4_dst_addr[IPV4_ADDR_LEN];
static u8 *forward_mdns_frame;
static u16 trans_id;
static u8 wake_up_flag;
static u8 tcp_wake_up_flag;
static s8 response_flag;
u16 forward_mdns_frame_size;
u8 mdns_passthrough_status;
s32 mdns_record_key = -1;

static void print_eth_addr(u8 *s, u8 *d)
{
	PRINT(PRINT_DEBUG, "src mac: %02x:%02x:%02x:%02x:%02x:%02x\n",
	      s[0], s[1], s[2], s[3], s[4], s[5]);
	PRINT(PRINT_DEBUG, "dst mac: %02x:%02x:%02x:%02x:%02x:%02x\n",
	      d[0], d[1], d[2], d[3], d[4], d[5]);
}

static void print_ipv4_addr(u8 *s, u8 *d)
{
	PRINT(PRINT_DEBUG, "src ip: %d.%d.%d.%d\n", s[0], s[1], s[2], s[3]);
	PRINT(PRINT_DEBUG, "dst ip: %d.%d.%d.%d\n", d[0], d[1], d[2], d[3]);
}

#ifdef MDNS_IPV6
static void print_ipv6_addr(u8 *s, u8 *d)
{
	PRINT(PRINT_DEBUG, "src ip: " PRINT_IPV6ADDR "\n",
	      s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7],
	      s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15]);
	PRINT(PRINT_DEBUG, "dst ip: " PRINT_IPV6ADDR "\n",
	      d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7],
	      d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15]);
}
#endif

#ifdef OFFLOAD_MDNS_DEBUG
static void mem_dump(char *label, u8 *addr, u16 len)
{
	u16 i;
	u8 *c;

	if (!addr)
		return;

	c = (u8 *)addr;
	printf("label: %s, addr: %p, size: %d:\n", label, addr, len);
	for (i = 0; i  < len; i++) {
		printf("%02x ", *(c + i));
		if (((i + 1) & 0x0f) == 0)
			printf("\r\n");
		else if (((i + 1) & 0x07) == 0)
			printf(" ");
	}
	printf("\r\n");
}
#endif

static u32 ip_checksum(const void *vptr, u32 nbytes)
{
	u32 sum;
	u16 oddbyte;
	const u16 *ptr;

	sum = 0;
	ptr = vptr;
	while (nbytes > 1) {
		sum += *ptr++;
		nbytes -= 2;
	}
	if (nbytes == 1) {
		oddbyte = 0;
		((u8 *)&oddbyte)[0] = *(u8 *)ptr;
		((u8 *)&oddbyte)[1] = 0;
		sum += oddbyte;
	}
	sum = (sum >> 16) + (sum & 0xffff);
	sum += (sum >> 16);
	sum = ~sum & 0xffff;

	return sum;
}

void mdns_reset_all(bool pre_call, void **pp_data)
{
	if (pre_call)
		memset(mdns_env, 0, sizeof(struct mdns_offload_tag));
}

void mdns_add_response(bool pre_call, void **pp_data)
{
	struct mdns_protocol_data *mpd, *tmp_mpd;
	struct match_criteria *mc;
	static u8 reuse_index;
	u8 i, j, k;
	u8 index = 0;
	s8 cover_index = -1;
	u8 *domain_name = NULL;
	u8 *tmp_domain_name = NULL;

	if (pre_call) {
		*pp_data = malloc(sizeof(struct mdns_protocol_data));
		if (!(*pp_data)) {
			mdns_record_key = -1;
			return;
		}
	} else {
		tmp_mpd = (struct mdns_protocol_data *)*pp_data;
		if (!tmp_mpd) {
			mdns_record_key = -1;
			return;
		}

		for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
			mpd = &mdns_env->responses[i];
			if (!mpd->valid)
				continue;

			for (j = 0; j < mpd->list_len; j++) {
				mc = &mpd->list_criteria[j];
				if (mc->type == MDNS_TYPE_PTR)
					domain_name = &mpd->raw_offload_packet[0] + mc->offset;
					break;
			}

			for (j = 0; j < tmp_mpd->list_len; j++) {
				mc = &tmp_mpd->list_criteria[j];
				if (mc->type == MDNS_TYPE_PTR)
					tmp_domain_name = &tmp_mpd->raw_offload_packet[0] +
							mc->offset;
					break;
			}

			if (!tmp_domain_name || !domain_name)
				continue;

			k = 0;
			while ((tmp_domain_name[k] != 0) && (domain_name[k] != 0)) {
				if (tmp_domain_name[k] != domain_name[k])
					break;
				k++;
			}

			if (tmp_domain_name[k] == 0 && domain_name[k] == 0)
				cover_index = i;
		}

		if (cover_index >= 0) {
			index = cover_index;
			PRINT(PRINT_DEBUG, "cover index: %d\n", cover_index);
		} else {
			for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
				mpd = &mdns_env->responses[i];
				if (!mpd->valid)
					break;
			}

			if (i >= MDNS_RESPONSE_MAX) {
				PRINT(PRINT_DEBUG, "reuse index: %d\n", reuse_index);
				index = reuse_index;
				reuse_index = (i + 1) % MDNS_RESPONSE_MAX;
			} else {
				PRINT(PRINT_DEBUG, "use index: %d\n", i);
				index = i;
			}
		}

		PRINT(PRINT_DEBUG, "add new response, index: %d\n", index);
		mpd = &mdns_env->responses[index];
		memcpy(mpd, tmp_mpd, sizeof(struct mdns_protocol_data));
		PRINT(PRINT_DEBUG, "responses[%d].valid: %d\n", index, mpd->valid);
		mdns_record_key = index;
out:
		free(tmp_mpd);
		tmp_mpd = NULL;
	}
}

void mdns_remove_response(bool pre_call, void **pp_data)
{
	if (mdns_record_key < 0 || mdns_record_key >= MDNS_RESPONSE_MAX)
		return;

	if (pre_call) {
		PRINT(PRINT_DEBUG, "responses[%d].valid <== false\n", mdns_record_key);
		mdns_env->responses[mdns_record_key].valid = false;
	}
}

void mdns_get_reset_hit_count(bool pre_call, void **pp_data)
{
	if (mdns_record_key < 0 || mdns_record_key >= MDNS_RESPONSE_MAX)
		return;

	if (pre_call)
		*pp_data = &mdns_env->responses[mdns_record_key].hit_counter;
	else
		mdns_env->responses[mdns_record_key].hit_counter = 0;
}

void mdns_get_reset_miss_count(bool pre_call, void **pp_data)
{
	if (!pre_call)
		mdns_env->miss_counter = 0;
}

void mdns_add_pass_through(bool pre_call, void **pp_data)
{
	u8 index = 0;

	if (pre_call) {
		while (index < MDNS_PASSTHROUGH_MAX) {
			if (!mdns_env->passthrough[index].valid)
				break;
			index++;
		}

		if (index < MDNS_PASSTHROUGH_MAX) {
			*pp_data = &mdns_env->passthrough[index];
		} else {
			*pp_data = NULL;
			mdns_passthrough_status = 0;
		}
	} else {
		if (!(*pp_data)) {
			mdns_passthrough_status = 0;
			return;
		}

		while (index < MDNS_PASSTHROUGH_MAX) {
			if (*pp_data == &mdns_env->passthrough[index] &&
			    mdns_env->passthrough[index].qname_len >= MDNS_QNAME_LENGTH_MAX)
				mdns_env->passthrough[index].valid = false;
			index++;
		}
		mdns_passthrough_status = 1;
	}
}

void mdns_remove_pass_through(bool pre_call, void **pp_data)
{
	u8 index = 0;
	struct mdns_passthrough *tmp;

	if (pre_call) {
		*pp_data = malloc(sizeof(struct mdns_passthrough));
		if (!(*pp_data))
			return;
	} else {
		tmp = (struct mdns_passthrough *)*pp_data;
		if (!tmp)
			return;

		if (tmp->qname_len >= MDNS_QNAME_LENGTH_MAX)
			goto out;

		while (index < MDNS_PASSTHROUGH_MAX) {
			if (!memcmp(mdns_env->passthrough[index].qname, tmp->qname, tmp->qname_len))
				mdns_env->passthrough[index].valid = false;
			index++;
		}
out:
		free(tmp);
		tmp = NULL;
	}
}

void mdns_get_frame_info(bool pre_call, void **pp_data)
{
	if (!forward_mdns_frame)
		return;

	if (pre_call) {
		*pp_data = forward_mdns_frame;
	} else {
		free(forward_mdns_frame);
		forward_mdns_frame = NULL;
		forward_mdns_frame_size = 0;
	}
}

static s16 mdns_get_query_information(u8 *mdns_pattern, u8 *query_start, u16 len,
				      struct mdns_query *query)
{
	int i, j;
	int sub_len;
	u16 pos, compressed_pos;
	u8 pos_offset = 0;
	u8 *end_pos = NULL;
	u8 *name_pos = query_start;

	// get qname
	i = 0;
	while ((*name_pos != 0) && (name_pos < (mdns_pattern + len))) {
		if (((*name_pos & 0xc0) == 0xc0) && ((name_pos + 1) < (mdns_pattern + len))) {
			if (!end_pos) {
				end_pos = name_pos + 2;
				pos_offset = i + 2;
			}
			compressed_pos = *(name_pos + 1) | (((*name_pos) & 0x3f) << 8);
			name_pos = mdns_pattern + compressed_pos;
			continue;
		}

		if (i < MDNS_QNAME_LENGTH_MAX)
			query->qname[i] = *name_pos;

		name_pos++;
		i++;
	}

	// end flag
	query->qname[i] = 0;

	// display query name
	PRINT(PRINT_DEBUG, "query qname: %s\n", query->qname);
	i = 0;
	while (query->qname[i] != 0) {
		sub_len = query->qname[i];
		if (sub_len + i >= MDNS_QNAME_LENGTH_MAX)
			break;
		i++;
		for (j = 0; j < sub_len; ++j, ++i) {
			if (query->qname[i] == 0)
				break;
		}
	}

	// get qtype
	if (pos_offset == 0)
		end_pos = name_pos + 1;
	else
		end_pos = query_start + pos_offset;
	query->qtype = HTONS(*(u16 *)end_pos);
	end_pos += 2;
	PRINT(PRINT_DEBUG, "query type: %d\n", query->qtype);

	query->data = HTONS(*(u16 *)end_pos);
	end_pos += 2;

	mdns_env->reply_qu = (query->data) & (1ULL << (15));
	PRINT(PRINT_DEBUG, "reply_qu: %d\n", mdns_env->reply_qu);

	return end_pos - query_start;
}

static void mdns_check_is_match(struct mdns_query *query)
{
	u8 i, j, k;
	u8 *domain_name;
	u8 *raw_end;
	u8 *check_name = query->qname;
	u16 pos_offset;
	struct mdns_protocol_data *mpd;

	// check the query with every response
	for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
		if (!mdns_env->responses[i].valid) {
			PRINT(PRINT_DEBUG, "responses[%d] is invalid. IGNORE it.\n", i);
			continue;
		}

		mpd = &mdns_env->responses[i];
		raw_end = &mpd->raw_offload_packet[0] + mpd->raw_len;
		// check the query with the list_criteria of the responses
		for (j = 0; j < mpd->list_len; j++) {
			PRINT(PRINT_DEBUG, "list_type: %d\n", mpd->list_criteria[j].type);
			if (query->qtype != mpd->list_criteria[j].type &&
			    query->qtype != MDNS_TYPE_ANY)
				continue;

			domain_name = &mpd->raw_offload_packet[0] + mpd->list_criteria[j].offset;
			k = 0;
			PRINT(PRINT_DEBUG, "domain_name: %s\n", domain_name);
			while ((query->qname[k] != 0) && (domain_name < raw_end)) {
				// decompress domain name in responses
				if (((*domain_name & 0xC0) == 0xC0) &&
				    ((domain_name + 1) < raw_end)) {
					pos_offset = ((*domain_name) & 0x3f) << 8 |
							*(domain_name + 1);
					domain_name = &mpd->raw_offload_packet[0] + pos_offset;
					continue;
				}

				// skip case sensitive
				if (uppertolower(query->qname[k]) != uppertolower(*domain_name))
					break;

				domain_name++;
				k++;
			}
			// match name
			if (query->qname[k] == 0) {
				mpd->hit_counter++;
				// set the match responses
				mdns_env->match_flag |= (1 << i);
				PRINT(PRINT_DEBUG, "match: 0x%04x\n", mdns_env->match_flag);
				PRINT(PRINT_DEBUG, "MDNS responses[%d] matched\n", i);
				break;
			}
		}
	}
}

static void mdns_check_passthrough(struct mdns_query *query)
{
	s32 n, i;
	bool match;

	if (mdns_env->passthrough_behavior != PASSTHROUGH_LIST)
		return;

	for (i = 0; i < MDNS_PASSTHROUGH_MAX; i++) {
		match = true;
		if (!mdns_env->passthrough[i].valid)
			continue;

		n = 0;
		while (n < MDNS_QNAME_LENGTH_MAX && query->qname[n] != 0) {
			// skip case sensitive
			if (uppertolower(query->qname[n]) !=
				uppertolower(mdns_env->passthrough[i].qname[n])) {
				match = false;
				break;
			}
			n++;
		}

		if (match) {
			mdns_env->passthrough_flag |= (1 << i);
			break;
		}
	}
}

static s32 mdns_build_response(u8 *txframe, u8 *ip_dst, u16 trans_id)
{
	struct ipv4_header *ipv4_hdr;
	struct udp_header *udp;
	struct mdns_pattern *mdns_txframe;
	u8 index;
	u16 offset;
	u16 udp_len, mdns_len, add_len;
	u8 *mdns_start;
	u8 *ip_dst_addr;
	// ipv4 multi ip dst addr  224.0.0.251
	u8 multi_ipv4_ip_dst_addr[IPV4_ADDR_LEN] = {
		0xe0, 0x00, 0x00, 0xfb
	};

	offset = 0;

	ipv4_hdr = (struct ipv4_header *)txframe;
	offset += IPV4_HEADER_LEN;

	udp = (struct udp_header *)(txframe + offset);
	udp->dst_port = HTONS(MDNS_SRC_DEST_PORT);
	udp->src_port = HTONS(MDNS_SRC_DEST_PORT);
	offset += UDP_HDR_LEN;

	mdns_txframe = (struct mdns_pattern *)(txframe + offset);
	mdns_txframe->trans_id = HTONS(0x0000);
	mdns_txframe->flags = HTONS(0x0000);
	mdns_txframe->questions = HTONS(0x0000);
	mdns_txframe->answer_rrs = HTONS(0x0000);
	mdns_txframe->auth_rrs = HTONS(0x0000);
	mdns_txframe->additional_rrs = HTONS(0x0000);

	index = 0;
	mdns_len = 0;
	mdns_start = (u8 *)(txframe + offset);
	while (mdns_env->match_flag) {
		if ((mdns_env->match_flag & (1 << index)) &&
		    (mdns_len + mdns_env->responses[index].raw_len) < MDNS_REPLY_DATA_LENGTH_MAX) {
			/* If there is still enough space for current response_data,
			 * it should join in the first
			 * the current response_data is not first one
			 */
			if ((u8 *)mdns_start != (u8 *)mdns_txframe) {
				// the first response_data already contains mdns-header
				add_len = mdns_env->responses[index].raw_len -
					sizeof(struct mdns_pattern);
				// update the answer_rrs
				mdns_txframe->answer_rrs =
					HTONS(mdns_env->responses[index].list_len +
					NTOHS(mdns_txframe->answer_rrs));
				memcpy(mdns_start,
				       mdns_env->responses[index].raw_offload_packet +
				       sizeof(struct mdns_pattern), add_len);
				mdns_len += add_len;
				mdns_start += add_len;
			} else {
				// the first response_data
				memcpy(mdns_start,
				       mdns_env->responses[index].raw_offload_packet,
				       mdns_env->responses[index].raw_len);
				mdns_len += mdns_env->responses[index].raw_len;
				mdns_start += mdns_env->responses[index].raw_len;
			}
		}
		index++;
		if (index >= MDNS_RESPONSE_MAX)
			break;
	}

	//set tid
	mdns_txframe->trans_id = trans_id;
	offset += mdns_len;

	udp_len = UDP_HDR_LEN + mdns_len;
	udp->len = HTONS(udp_len);

	///build struct ipv4_header
	mdns_env->reply_iphdr_id++;
	ipv4_hdr->version = 0x4;
	ipv4_hdr->header_len = 0x5;
	ipv4_hdr->tos = 0x00;
	ipv4_hdr->tot_len = HTONS(udp_len + IPV4_HEADER_LEN);
	ipv4_hdr->id = HTONS(mdns_env->reply_iphdr_id);
	ipv4_hdr->frag_off = HTONS(0x0000);
	ipv4_hdr->ttl = 0x00;
	ipv4_hdr->protocol = IPPROTO_UDP;
	ipv4_hdr->checksum = HTONS(0x0000);
	ip_dst_addr = mdns_env->reply_qu ? ip_dst : multi_ipv4_ip_dst_addr;
	memcpy(ipv4_hdr->src_ip_addr, ipv4Address, IPV4_ADDR_LEN);
	memcpy(ipv4_hdr->dst_ip_addr, ip_dst_addr, IPV4_ADDR_LEN);

	//UDP checksum
	ipv4_hdr->checksum = udp->len;
	ipv4_hdr->ttl = 0x00;
	udp->checksum = HTONS(0x0000);
	udp->checksum = ip_checksum(((u8 *)udp - 12), udp_len + 12);

	//IPv4 checksum
	ipv4_hdr->checksum = HTONS(0x0000);
	ipv4_hdr->ttl = 0xff;
	ipv4_hdr->checksum = ip_checksum((u8 *)ipv4_hdr, IPV4_HEADER_LEN);

	return offset;
}

static void mdns_queries_reply(u8 *mac_dst, u8 *frame, u16 trans_id)
{
	u8 *reply;
	s32 reply_len;
	u8 *mac_dst_addr;
	// ipv4 multi mac dst addr 01:00:5e:00:00:fb
	u8 multi_ipv4_mac_dst_addr[MAC_ADDR_LEN] = {
		0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb
	};

	// reply all complete or do not match any
	if (mdns_env->match_flag == 0)
		return;

	reply_len = sizeof(u8) * IPV4_HEADER_LEN + UDP_HDR_LEN + MDNS_REPLY_DATA_LENGTH_MAX;
	reply = (u8 *)malloc(reply_len);
	if (!reply)
		return;

	reply_len = mdns_build_response(reply, ipv4_dst_addr, trans_id);
	if (reply_len <= 0)
		goto out;

	PRINT(PRINT_DEBUG, "send mdns response\n");
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("mdns reply", reply, reply_len);
#endif
	mac_dst_addr = mdns_env->reply_qu ? mac_dst : multi_ipv4_mac_dst_addr;
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("mac_dst_addr", mac_dst_addr, MAC_ADDR_LEN);
	mem_dump("mac_src_addr", mac_src_addr, MAC_ADDR_LEN);
#endif
	vPackManagerSend(mac_dst_addr, mac_src_addr, TYPE_IPv4, reply, reply_len);

out:
	if (reply) {
		free(reply);
		reply = NULL;
	}
}

static int get_ids(unsigned short flag, int ids[])
{
	int count = 0;
	int i;

	for (i = 0; i < 8 * sizeof(flag); i++) {
		if ((flag >> i) & 1U)
			ids[count++] = i;
	}
	return count;
}

static int get_response_id(u16 port)
{
	int ids[16];
	int count;
	int i;

	count = get_ids(mdns_env->match_flag, ids);
	PRINT(PRINT_DEBUG, "get_ids return %d\n", count);
	if (count == 0)
		return -1;

	for (i = 0; i < count; i++) {
		if (mdns_env->responses[ids[i]].web_port == port) {
			PRINT(PRINT_DEBUG, "port %d matched in responses[%d]\n", port, ids[i]);
			return ids[i];
		}
	}

	return -1;
}

static s8 mdns_rxframe_handle(u8 *frame, u16 len)
{
	struct mdns_pattern *mdns;
	struct mdns_query query;
	u16 mdns_flag, questions;
	u16 compress_len, i;
	u8 *mdns_data;

	mdns = (struct mdns_pattern *)frame;

	//Drop response, Only handle query
	mdns_flag = HTONS(mdns->flags);
	if (mdns_flag & MDNS_FLAGS_RESPONSE_BIT)
		return 0;

#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t2 = timere_read_us();
#endif

	PRINT(PRINT_DEBUG, "mdns query received\n");
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("mdns query", frame, len);
#endif

	questions = HTONS(mdns->questions);
	mdns_data = (u8 *)(mdns + 1);
	mdns_env->match_flag = 0;
	mdns_env->passthrough_flag = 0;

	for (i = 0; i < questions; i++) {
		compress_len = mdns_get_query_information((u8 *)mdns, mdns_data, len, &query);
		if (compress_len < MDNS_QNAME_LENGTH_MAX) {
			mdns_check_is_match(&query);
			if (mdns_env->match_flag == 0)
				mdns_check_passthrough(&query);
		}
		mdns_data += compress_len;
	}

#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t3 = timere_read_us();
#endif

	if (mdns_env->match_flag != 0) {
		/* match resp frame, build mdns resp frame to response mdns query
		 * in case of the device of query not receive, transmit twice
		 */
		PRINT(PRINT_DEBUG, "match successful, response\n");
		response_flag = 1;
		trans_id = mdns->trans_id;
#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t4 = timere_read_us();
#endif
		return 0;
	}

	mdns_env->miss_counter++;
	if (mdns_env->passthrough_flag != 0) {
		if (!wake_up_flag && forward_mdns_frame_size == 0) {
			wake_up_flag = 1;
			PRINT(PRINT_DEBUG, "wake_up_flag<== 1\n");
			PRINT(PRINT_DEBUG, "match passthrough_list, wakeup host\n");
		}
		return 0;
	}

	PRINT(PRINT_DEBUG, "neither match resp frame nor passthrough_lit, drop\n");
	return 0;
}

static s8 arp_rxframe_handle(u8 *frame, u16 len)
{
	u8 *reply;
	u8 *mac_dst_addr;
	s32 reply_len;
	struct arp *arp_req, *arp_resp;
	unsigned int my_ip;

	reply_len = sizeof(u8) * ARP_SIZE;
	reply = (u8 *)malloc(reply_len);
	if (!reply)
		return 0;

	arp_req = (struct arp *)frame;
	my_ip = *((unsigned int *)ipv4Address);

	if (NTOHS(arp_req->hw_type) != 1 ||
	    NTOHS(arp_req->proto_type) != ETHERTYPE_IPV4 ||
	    NTOHS(arp_req->opcode) != ARP_REQUEST ||
	    arp_req->target_ip != my_ip)
		goto out;

	PRINT(PRINT_DEBUG, "recv arp req\n");
	print_ipv4_addr((u8 *)&arp_req->sender_ip, (u8 *)&arp_req->target_ip);

	arp_resp = (struct arp *)reply;

	arp_resp->hw_type = HTONS(1);
	arp_resp->proto_type = HTONS(ETHERTYPE_IPV4);
	arp_resp->hw_len = MAC_ADDR_LEN;
	arp_resp->proto_len = 4;
	arp_resp->opcode = HTONS(ARP_RESPONSE);
	memcpy(arp_resp->sender_mac, mac_src_addr, MAC_ADDR_LEN);
	arp_resp->sender_ip = my_ip;
	memcpy(arp_resp->target_mac, arp_req->sender_mac, MAC_ADDR_LEN);
	arp_resp->target_ip = arp_req->sender_ip;

	PRINT(PRINT_DEBUG, "send arp response\n");
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("arp resp", reply, reply_len);
#endif
	mac_dst_addr = arp_req->sender_mac;
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("mac_dst_addr", mac_dst_addr, MAC_ADDR_LEN);
	mem_dump("mac_src_addr", mac_src_addr, MAC_ADDR_LEN);
#endif
	vPackManagerSend(mac_dst_addr, mac_src_addr, TYPE_ARP, reply, reply_len);

out:
	free(reply);
	reply = NULL;
	return 0;
}

static s8 tcp_rxframe_handle(u8 *frame, u16 len)
{
	struct ipv4_header *ipv4_head;
	struct tko_tcp_hdr *tcp;
	u16 src_port, dest_port;
	u16 ip_hdr_size;
	u16 flags;
	int response_id;
	int is_syn_segment;

	if (mdns_env->match_flag == 0) {
		PRINT(PRINT_DEBUG, "DISCARD TCP for match_flag is 0\n");
		return 0;
	}

	tcp = (struct tko_tcp_hdr *)frame;
	src_port = HTONS(tcp->src_port);
	dest_port = HTONS(tcp->dst_port);
	PRINT(PRINT_DEBUG, "src_port: %d, dest_port: %d\n", src_port, dest_port);

	response_id = get_response_id(dest_port);
	if (response_id != -1) {
		flags = HTONS(tcp->hdrlen_rsvd_flags) & 0x01FF;
		is_syn_segment = (flags & TCP_SYN_FLAG) && !(flags & TCP_ACK_FLAG);
		ip_hdr_size = sizeof(struct ipv4_header);
		ipv4_head = (struct ipv4_header *)(frame - ip_hdr_size);

		if (!is_syn_segment) {
			PRINT(PRINT_DEBUG, "NO wake up: TCP port: %d for !SYN\n", dest_port);
		} else if (memcmp(ipv4Address, ipv4_head->dst_ip_addr, IPV4_ADDR_LEN)) {
			PRINT(PRINT_DEBUG, "My IpAddr: %d.%d.%d.%d\n",
			      ipv4Address[0], ipv4Address[1], ipv4Address[2], ipv4Address[3]);
			PRINT(PRINT_DEBUG, "NO wake up: TCP port: %d for OTHER HOST\n", dest_port);
		} else {
			PRINT(PRINT_DEBUG, "wake up: TCP port: %d\n", dest_port);
			PRINT(PRINT_DEBUG, "match: 0x%04x\n", mdns_env->match_flag);
			mdns_env->match_flag = 0;
			tcp_wake_up_flag = 1;
			vETHWakeup(ETH_WAKEUP_MDNS, false);
		}
		return 1;
	}
	return 0;
}

static s8 udp_rxframe_handle(u8 *frame, u16 len)
{
	struct ipv4_header *ipv4_head;
	struct udp_header *udp;
	u16 src_port, dest_port;
	u16 ip_hdr_size;
	u16 offset, udp_hdr_size;

	udp = (struct udp_header *)frame;
	udp_hdr_size = sizeof(struct udp_header);
	src_port = HTONS(udp->src_port);
	dest_port = HTONS(udp->dst_port);

	PRINT(PRINT_DEBUG, "src_port: %d, dest_port: %d\n", src_port, dest_port);
	if (src_port != MDNS_SRC_DEST_PORT || dest_port != MDNS_SRC_DEST_PORT)
		return 0;

	ip_hdr_size = sizeof(struct ipv4_header);
	ipv4_head = (struct ipv4_header *)(frame - ip_hdr_size);
	memcpy(ipv4_dst_addr, ipv4_head->src_ip_addr, IPV4_ADDR_LEN);

	offset += udp_hdr_size;
	mdns_rxframe_handle(frame + offset, len - offset);
	return 0;
}

static s8 ipv4_rxframe_handle(u8 *frame, u16 len)
{
	struct ipv4_header *ipv4_head;
	u16 offset, ip_hdr_size;
	u8 proto;

	offset = 0;
	ipv4_head = (struct ipv4_header *)frame;
	ip_hdr_size = sizeof(struct ipv4_header);
	proto = ipv4_head->protocol;
	print_ipv4_addr((u8 *)ipv4_head->src_ip_addr, (u8 *)ipv4_head->dst_ip_addr);

	PRINT(PRINT_DEBUG, "proto: %d\n", proto);
	if (proto != IPPROTO_TCP && proto != IPPROTO_UDP)
		return 0;

	offset += ip_hdr_size;
	if (proto == IPPROTO_TCP) {
		tcp_rxframe_handle(frame + offset, len - offset);
		return 0;
	}

	udp_rxframe_handle(frame + offset, len - offset);
	return 0;
}

#ifdef MDNS_IPV6
static s8 ipv6_rxframe_handle(u8 *frame, u16 len)
{
	struct ipv6_header *ipv6_head;
	u16 offset, ip_hdr_size;
	u8 proto;

	offset = 0;
	ipv6_head = (struct ipv6_header *)frame;
	ip_hdr_size = sizeof(struct ipv6_header);
	proto = ipv6_head->next_header;
	print_ipv6_addr(ipv6_head->src_ip_addr, ipv6_head->dst_ip_addr);

	PRINT(PRINT_DEBUG, "proto: %d\n", proto);
	if (proto != IPPROTO_TCP && proto != IPPROTO_UDP)
		return 0;

	offset += ip_hdr_size;
	if (proto == IPPROTO_TCP) {
		tcp_rxframe_handle(frame + offset, len - offset);
		return 0;
	}

	udp_rxframe_handle(frame + offset, len - offset);
	return 0;
}
#endif

static void set_mac_filter(void)
{
#ifdef MAC_FILTER
	//MAC_Packet_Filter
	*((unsigned int *)(0xfe368000 + 0x8)) |= (1 << 2);
	*((unsigned int *)(0xfe368000 + 0x8)) |= (1 << 10);
	*((unsigned int *)(0xfe368000 + 0x8)) |= (1 << 21);

#ifdef MDNS_IPV6
	//MAC_Hash_Table_Reg0
	*((unsigned int *)(0xfe368000 + 0x10)) |= (1 << 17);
#endif

	//MAC_Hash_Table_Reg1
	*((unsigned int *)(0xfe368000 + 0x14)) |= (1 << 16);

#else
	//MAC_Packet_Filter
	*((unsigned int *)(0xfe368000 + 0x8)) |= (1 << 4);
#endif
}

static bool arp_packet_handler(u8 *dst, u8 *src, u16 type, u8 *payload, u16 length)
{
	static u16 cnt;

	PRINT(PRINT_DEBUG, "===== arp cnt: %5d =====\n", ++cnt);
	PRINT(PRINT_DEBUG, "wake_up_flag=%d\n", wake_up_flag);
	PRINT(PRINT_DEBUG, "tcp_wake_up_flag=%d\n", tcp_wake_up_flag);
	if (wake_up_flag)
		return false;

	if (tcp_wake_up_flag)
		return false;

	PRINT(PRINT_DEBUG, "eth type: 0x%04x, len=%d\n", type, length);
	print_eth_addr(src, dst);
	arp_rxframe_handle(payload, length);

	return true;
}

static void mdns_wake_up(u8 *dst, u8 *src, u16 type, u8 *payload, u16 length)
{
	u16 frame_len;

	frame_len = length + LLC_ETHER_HDR_LEN;
	forward_mdns_frame = (u8 *)malloc(sizeof(u8) * frame_len);
	if (!forward_mdns_frame)
		return;

	memcpy(forward_mdns_frame, dst, MAC_ADDR_LEN);
	memcpy(forward_mdns_frame + MAC_ADDR_LEN, src, MAC_ADDR_LEN);
	memcpy(forward_mdns_frame + 2 * MAC_ADDR_LEN, &type, 2);
	memcpy(forward_mdns_frame + LLC_ETHER_HDR_LEN, payload, length);
	forward_mdns_frame_size = frame_len;
#ifdef OFFLOAD_MDNS_DEBUG
	mem_dump("forward", forward_mdns_frame, forward_mdns_frame_size);
#endif
	vETHWakeup(ETH_WAKEUP_MDNS, false);
#ifdef STATISTICAL_TIME_WAKEUP
	wake_up_t2 = timere_read_us();
	printf("wake_up_t1: %d, wake_up_t2: %d\n", wake_up_t1, wake_up_t2);
	wake_up_t1 = 0;
	wake_up_t2 = 0;
#endif
}

static bool ipv4_packet_handler(u8 *dst, u8 *src, u16 type, u8 *payload, u16 length)
{
	static u16 cnt;
#ifdef STATISTICAL_TIME_RX_FRAME
	static u32 rx_cnt;
#endif

#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t1 = timere_read_us();
#endif

#ifdef STATISTICAL_TIME_WAKEUP
	wake_up_t1 = timere_read_us();
#endif

#ifdef STATISTICAL_TIME_RX_FRAME
	rx_cnt++;
	if (rx_cnt == 1000) {
		ts = timere_read_us();
	} else if (rx_cnt == 6000) {
		td = timere_read_us();
		nsec = (td - ts);
		msec = nsec / 1000;
		printf("ts: %d\n", ts);
		printf("td: %d\n", td);
		printf("rx time: %d us, %d ms\n", nsec, msec);
		printf("rx rate: %d frame/s\n", (5000 * 1000 / msec));
		rx_cnt = 0;
		ts = 0;
		td = 0;
		nsec = 0;
		nsec = 0;
	}
#endif

	PRINT(PRINT_DEBUG, "===== ipv4 cnt: %5d =====\n", ++cnt);
	PRINT(PRINT_DEBUG, "wake_up_flag=%d\n", wake_up_flag);
	PRINT(PRINT_DEBUG, "tcp_wake_up_flag=%d\n", tcp_wake_up_flag);
	if (wake_up_flag)
		return false;

	if (tcp_wake_up_flag)
		return false;

	PRINT(PRINT_DEBUG, "eth type: 0x%04x, len=%d\n", type, length);
	print_eth_addr(src, dst);
	ipv4_rxframe_handle(payload, length);

#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t5 = timere_read_us();
#endif

	if (response_flag == 1) {
		mdns_queries_reply(src, payload, trans_id);
		response_flag = 0;
	}

	if (wake_up_flag == 1)
		mdns_wake_up(dst, src, type, payload, length);

#ifdef STATISTICAL_TIME_PROCESS_FRAME
	t6 = timere_read_us();
#endif
#ifdef STATISTICAL_TIME_PROCESS_FRAME
	printf("t1: %d, t2: %d, t3: %d\n", t1, t2, t3);
	printf("t4: %d, t5: %d, t6: %d\n", t4, t5, t6);
#endif
	return true;
}

#ifdef MDNS_IPV6
static bool ipv6_packet_handler(u8 *dst, u8 *src, u16 type, u8 *payload, u16 length)
{
	static u16 cnt;

	PRINT(PRINT_DEBUG, "===== cnt: %5d =====\n", ++cnt);
	PRINT(PRINT_DEBUG, "wake_up_flag=%d\n", wake_up_flag);
	PRINT(PRINT_DEBUG, "tcp_wake_up_flag=%d\n", tcp_wake_up_flag);
	if (wake_up_flag)
		return false;

	if (tcp_wake_up_flag)
		return false;

	PRINT(PRINT_DEBUG, "eth type: 0x%04x, len=%d\n", type, length);
	print_eth_addr(src, dst);
	ipv6_rxframe_handle(payload, length);

	return true;
}
#endif

#ifdef PRINT_RESPONSES
static void print_responses(void)
{
	struct mdns_protocol_data *mpd;
	struct match_criteria *mc;
	u8 i, j;
	u8 *domain_name;

	for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
		mpd = &mdns_env->responses[i];
		PRINT(PRINT_DEBUG, "=== responses[%d].valid: %d ===\n", i, mpd->valid);
#ifdef OFFLOAD_MDNS_DEBUG
		mem_dump("responses", mpd->raw_offload_packet, mpd->raw_len);
#endif
		PRINT(PRINT_DEBUG, "responses[%d].list_len: %d\n", i, mpd->list_len);
		for (j = 0; j < mpd->list_len; j++) {
			mc = &mpd->list_criteria[j];
			domain_name = &mpd->raw_offload_packet[0] + mc->offset;
			PRINT(PRINT_DEBUG, "\t criteria[%d].type: %d\n", j, mc->type);
			PRINT(PRINT_DEBUG, "\t criteria[%d].offset: %d\n", j, mc->offset);
			if (mc->type != MDNS_TYPE_PTR)
				continue;
			PRINT(PRINT_DEBUG, "\t criteria[%d].name: %s\n", j, domain_name);
		}
	}
}
#endif

#ifdef MATCH_FAIL_PASSTH_SUCCESS_TEST
static void passth_wake_up_test(void)
{
	u8 i, j;
	struct mdns_protocol_data *mpd;
	struct match_criteria *mc;

	mdns_env->passthrough_behavior = PASSTHROUGH_LIST;
	for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
		mpd = &mdns_env->responses[i];
		for (j = 0; j < mpd->list_len; j++) {
			mc = &mpd->list_criteria[j];
			mc->type = MDNS_TYPE_NULL;
		}
	}
}
#endif

#ifdef MATCH_FAIL_PASSTH_FAIL_TEST
static void not_response_test(void)
{
	u8 i, j;
	struct mdns_protocol_data *mpd;
	struct match_criteria *mc;

	mdns_env->passthrough_behavior = DROP_ALL;
	for (i = 0; i < MDNS_RESPONSE_MAX; i++) {
		mpd = &mdns_env->responses[i];
		for (j = 0; j < mpd->list_len; j++) {
			mc = &mpd->list_criteria[j];
			mc->type = MDNS_TYPE_NULL;
		}
	}
}
#endif

void mdns_start(void)
{
	PRINT(PRINT_DEBUG, "mdns start\n");
	wake_up_flag = 0;
	tcp_wake_up_flag = 0;
	response_flag = 0;

	vMacGetHwAddr(mac_src_addr);
	set_mac_filter();

#ifdef MATCH_FAIL_PASSTH_SUCCESS_TEST
	passth_wake_up_test();
#endif

#ifdef MATCH_FAIL_PASSTH_FAIL_TEST
	not_response_test();
#endif

#ifdef PRINT_RESPONSES
	print_responses();
#endif

	vPackManagerTypeRegister(TYPE_ARP, arp_packet_handler);
	vPackManagerTypeRegister(TYPE_IPv4, ipv4_packet_handler);
#ifdef MDNS_IPV6
	vPackManagerTypeRegister(TYPE_IPv6, ipv6_packet_handler);
#endif
}

void mdns_stop(void)
{
	PRINT(PRINT_DEBUG, "mdns stop\n");
	vPackManagerTypeUnregister(TYPE_ARP, arp_packet_handler);
	vPackManagerTypeUnregister(TYPE_IPv4, ipv4_packet_handler);
#ifdef MDNS_IPV6
	vPackManagerTypeUnregister(TYPE_IPv6, ipv6_packet_handler);
#endif
	wake_up_flag = 0;
	tcp_wake_up_flag = 0;
	response_flag = 0;
}
