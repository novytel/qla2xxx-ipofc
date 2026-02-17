/*
 * QLogic Fibre Channel HBA Driver - IPoFC support
 * Copyright (c)  2003-2005 QLogic Corporation
 *
 * Adapted for kernel 6.12 in-tree qla2xxx driver.
 */
#include <linux/if_ether.h>
#include <linux/if_arp.h>
#include <linux/ip.h>
#include <linux/unaligned.h>
#include "qla_def.h"
#include "qla_ip.h"

#define BROADCAST_4G		0x7ff

extern struct list_head qla_hostlist;
extern rwlock_t qla_hostlist_lock;

static __u8 hwbroadcast_addr[ETH_ALEN] = { [0 ... ETH_ALEN - 1] = 0xFF };

static void
qla24xx_add_buffers(scsi_qla_host_t *vha, uint16_t unused, int ha_locked)
{
	int i;
	unsigned long flags = 0;
	struct buffer_cb *bcbs;
	struct ip_load_pool_24xx *pkt = NULL;
	struct risc_rec_entry *rentry = NULL;
	struct qla_hw_data *ha = vha->hw;
	struct req_que *req = vha->req;

	unused = 0;

	if (!ha_locked)
		spin_lock_irqsave(&ha->hardware_lock, flags);

	bcbs = vha->ip.receive_buffers;
	i = 0;
	while (1) {
		for (; i < vha->ip.max_receive_buffers; i++, bcbs++)
			if (!test_and_set_bit(BCB_RISC_OWNS_BUFFER,
			    &bcbs->state))
				break;

		if (i == vha->ip.max_receive_buffers)
			break;

		if (!pkt) {
			pkt = __qla2x00_alloc_iocbs(ha->base_qpair, NULL);
			if (!pkt) {
				ql_dbg(ql_dbg_disc, vha, 0x0,
				    "%s(%ld): failed to allocate "
				    "IP resource IOCB.\n", __func__,
				    vha->host_no);
				clear_bit(BCB_RISC_OWNS_BUFFER, &bcbs->state);
				break;
			}
			pkt->entry_type = IP_LOAD_POOL_24XX;
			rentry = pkt->buffers;
		}
		vha->ip.rec_entries_in++;

		rentry->handle = bcbs->handle;
		rentry->data_addr_low = cpu_to_le32(LSD(bcbs->skb_data_dma));
		rentry->data_addr_high = cpu_to_le32(MSD(bcbs->skb_data_dma));
		rentry++;

		pkt->buffer_count++;
		if (pkt->buffer_count == IP_POOL_BUFFERS) {
			wmb();
			qla2x00_start_iocbs(vha, req);
			pkt = NULL;
		}
	}

	if (pkt) {
		wmb();
		qla2x00_start_iocbs(vha, req);
	}

	if (!ha_locked)
		spin_unlock_irqrestore(&ha->hardware_lock, flags);
}

static int
qla24xx_ip_initialize(scsi_qla_host_t *vha)
{
	int status;
	static mbx_cmd_t mc;
	mbx_cmd_t *mcp = &mc;
	struct ip_init_cb_24xx *ipinit_cb;
	dma_addr_t ipinit_cb_dma;
	struct qla_hw_data *ha = vha->hw;

	ql_dbg(ql_dbg_disc, vha, 0x0, "%s: enter\n", __func__);

	status = 0;

	/* Wait for a ready state from the adapter */
	while (!vha->flags.init_done || ha->dpc_active) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(HZ);
	}

	/* Setup IP initialization control block */
	ipinit_cb = dma_alloc_coherent(&ha->pdev->dev,
	    sizeof(struct ip_init_cb_24xx), &ipinit_cb_dma, GFP_KERNEL);
	if (ipinit_cb) {
		memset(ipinit_cb, 0, sizeof(struct ip_init_cb_24xx));
		ipinit_cb->version = IPICB_VERSION;
		ipinit_cb->firmware_options = cpu_to_le16(BIT_2);
		ipinit_cb->header_size = cpu_to_le16(vha->ip.header_size);
		ipinit_cb->mtu = cpu_to_le16((uint16_t)vha->ip.mtu);
		ipinit_cb->receive_buffer_size =
		    cpu_to_le16((uint16_t)vha->ip.receive_buff_data_size);
		ipinit_cb->low_water_mark =
		    cpu_to_le16(IPICB_LOW_WATER_MARK);
		ipinit_cb->container_count =
		    cpu_to_le16(IPICB_BUFFER_CONTAINER_COUNT);

		/* Issue mailbox command to initialize IP firmware */
		mcp->mb[0] = MBC_INITIALIZE_IP;
		mcp->mb[2] = MSW(ipinit_cb_dma);
		mcp->mb[3] = LSW(ipinit_cb_dma);
		mcp->mb[6] = MSW(MSD(ipinit_cb_dma));
		mcp->mb[7] = LSW(MSD(ipinit_cb_dma));
		mcp->out_mb = MBX_7|MBX_6|MBX_3|MBX_2|MBX_0;
		mcp->in_mb = MBX_0;
		mcp->tov = 30;
		mcp->buf_size = sizeof(struct ip_init_cb_24xx);
		mcp->flags = MBX_DMA_OUT;

		status = qla2x00_mailbox_command(vha, mcp);
		if (status == QL_STATUS_SUCCESS) {
			/* IP initialization successful */
			ql_dbg(ql_dbg_disc, vha, 0x0,
			    "%s: successful\n", __func__);

			vha->ip.flags.enable_ip = 1;

			qla24xx_add_buffers(vha, 0, 0);

			/* Force database update */
			set_bit(LOOP_RESYNC_NEEDED, &vha->dpc_flags);
			set_bit(LOCAL_LOOP_UPDATE, &vha->dpc_flags);
			set_bit(REGISTER_FC4_NEEDED, &vha->dpc_flags);

			status = 1;
		} else {
			ql_dbg(ql_dbg_disc, vha, 0x0,
			    "%s: MBC_INITIALIZE_IP failed %x MB0 %x\n",
			    __func__, status, mcp->mb[0]);
			status = 0;
		}
		dma_free_coherent(&ha->pdev->dev,
		    sizeof(struct ip_init_cb_24xx),
		    ipinit_cb, ipinit_cb_dma);
	} else {
		ql_dbg(ql_dbg_disc, vha, 0x0,
		    "%s: memory allocation error\n", __func__);
	}

	return status;
}

void
qla24xx_ip_send_complete(scsi_qla_host_t *vha, uint32_t handle,
    uint16_t comp_status)
{
	struct send_cb *scb;

	/* Set packet pointer from queue entry handle */
	if (handle < MAX_SEND_PACKETS) {
		scb = vha->ip.active_scb_q[handle];
		if (scb) {
			vha->ip.ipreq_cnt--;
			vha->ip.active_scb_q[handle] = NULL;

			scb->comp_status = comp_status;
			dma_unmap_single(&vha->hw->pdev->dev,
			    scb->skb_data_dma,
			    scb->skb->len, DMA_TO_DEVICE);

			/* Return send packet to IP driver */
			vha->ip.send_completion_routine(scb);
			return;
		}
	}

	/* Invalid handle from RISC, reset RISC firmware */
	printk(KERN_WARNING
	    "%s: Bad IP send handle %x - aborting ISP\n", __func__, handle);

	set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);
}

void
qla24xx_ip_receive(scsi_qla_host_t *vha, void *iprec_ptr)
{
	struct ip_rec_entry_24xx *iprec_entry = iprec_ptr;
	uint32_t handle;
	uint32_t packet_size;
	uint16_t linked_bcb_cnt;
	uint32_t rec_data_size;
	uint16_t comp_status;
	struct buffer_cb *bcb;
	struct buffer_cb *nbcb;

	comp_status = le16_to_cpu(iprec_entry->comp_status);

	/* If split buffer, set header size for 1st buffer */
	if (comp_status & BIT_0)
		rec_data_size = vha->ip.header_size;
	else
		rec_data_size = vha->ip.receive_buff_data_size;

	handle = iprec_entry->buffer_handles[0];
	if (handle >= vha->ip.max_receive_buffers) {
		printk(KERN_WARNING
		    "%s: Bad IP buffer handle %x (> buffer_count)...Post ISP "
		    "Abort\n", __func__, handle);
		set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);
		return;
	}

	bcb = &((struct buffer_cb *)vha->ip.receive_buffers)[handle];

	if (!test_and_clear_bit(BCB_RISC_OWNS_BUFFER, &bcb->state)) {
		printk(KERN_WARNING
		    "%s: Bad IP buffer handle %x (!RISC_owned)...Post ISP "
		    "Abort\n", __func__, handle);
		set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);
		return;
	}

	packet_size = le16_to_cpu(iprec_entry->sequence_length);
	bcb->comp_status = comp_status;
	bcb->packet_size = packet_size;
	nbcb = bcb;

	/* Prepare any linked buffers */
	for (linked_bcb_cnt = 0; linked_bcb_cnt < IP_RCV_BUFFERS;
	    linked_bcb_cnt++) {
		if (packet_size > rec_data_size) {
			nbcb->rec_data_size = rec_data_size;
			packet_size -= rec_data_size;

			rec_data_size = vha->ip.receive_buff_data_size;

			handle = iprec_entry->buffer_handles[linked_bcb_cnt];
			if (handle >= vha->ip.max_receive_buffers) {
				printk(KERN_WARNING
				    "%s: Bad IP buffer handle %x (> "
				    "buffer_count - PS)...Post ISP Abort\n",
				    __func__, handle);
				set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);
				return;
			}
			nbcb->next_bcb = &((struct buffer_cb *)
			    vha->ip.receive_buffers)[handle];
			nbcb = nbcb->next_bcb;

			if (!test_and_clear_bit(BCB_RISC_OWNS_BUFFER,
			    &nbcb->state)) {
				printk(KERN_WARNING
				    "%s: Bad IP buffer handle %x "
				    "(!RISC_owned - PS)...Post ISP Abort\n",
				    __func__, handle);
				set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);
				return;
			}
		} else {
			nbcb->rec_data_size = packet_size;
			nbcb->next_bcb = NULL;
			break;
		}
	}

	/* Check for incoming ARP packet with matching IP address */
	if (le16_to_cpu(iprec_entry->service_class) == 0) {
		fc_port_t *fcport;
		struct packet_header *packethdr;

		packethdr = (struct packet_header *)bcb->skb_data;

		/* Scan list of IP devices to see if login needed */
		list_for_each_entry(fcport, &vha->vp_fcports, list)
			if (!memcmp(&fcport->port_name[2],
			    packethdr->networkh.s.na.addr, ETH_ALEN))
				break;
	}

	/* Pass received packet to IP driver */
	bcb->linked_bcb_cnt = linked_bcb_cnt + 1;
	vha->ip.receive_packets_routine(vha->ip.receive_packets_context, bcb);

	/* Keep track of RISC buffer pointer (for IP reinit) */
	vha->ip.rec_entries_out += linked_bcb_cnt + 1;
	if (vha->ip.rec_entries_out >= IP_BUFFER_QUEUE_DEPTH)
		vha->ip.rec_entries_out -= IP_BUFFER_QUEUE_DEPTH;
}


/**
 * qla2x00_convert_to_arp() - Convert an IP send packet to an ARP packet
 * @vha: SCSI driver HA context
 * @scb: The send_cb structure to convert
 *
 * Returns 1 if conversion successful.
 */
static int
qla2x00_convert_to_arp(scsi_qla_host_t *vha, struct send_cb *scb)
{
	struct sk_buff *skb;
	struct packet_header *packethdr;
	struct arp_header *arphdr;
	struct ip_header *iphdr;

	ql_dbg(ql_dbg_disc, vha, 0x0,
	    "%s: convert packet to ARP\n", __func__);

	skb = scb->skb;
	packethdr = scb->header;
	arphdr = (struct arp_header *)skb->data;
	iphdr = (struct ip_header *)skb->data;

	if (packethdr->snaph.ethertype == htons(ETH_P_IP)) {
		/* Convert IP packet to ARP packet */
		packethdr->networkh.d.na.naa = NAA_IEEE_MAC_TYPE;
		packethdr->networkh.d.na.unused = 0;
		memcpy(packethdr->networkh.d.na.addr,
		       hwbroadcast_addr, ETH_ALEN);
		packethdr->snaph.ethertype = htons(ETH_P_ARP);

		arphdr->ar_tip = iphdr->iph.daddr;
		arphdr->ar_sip = iphdr->iph.saddr;
		arphdr->arph.ar_hrd = htons(ARPHRD_IEEE802);
		arphdr->arph.ar_pro = htons(ETH_P_IP);
		arphdr->arph.ar_hln = ETH_ALEN;
		arphdr->arph.ar_pln = sizeof(iphdr->iph.daddr);
		arphdr->arph.ar_op = htons(ARPOP_REQUEST);
		memcpy(arphdr->ar_sha, packethdr->networkh.s.na.addr, ETH_ALEN);
		memset(arphdr->ar_tha, 0, ETH_ALEN);

		skb->len = sizeof(struct arp_header);
		return 1;
	}
	return 0;
}

/**
 * qla2x00_get_ip_loopid() - Retrieve loop id of an IP device.
 */
static int
qla2x00_get_ip_loopid(scsi_qla_host_t *vha,
		      struct packet_header *packethdr, uint16_t *loop_id)
{
	fc_port_t *fcport;

	/* Scan list of logged in IP devices for match */
	list_for_each_entry(fcport, &vha->vp_fcports, list) {
		if (memcmp(&fcport->port_name[2],
			   &(packethdr->networkh.d.fcaddr[2]), ETH_ALEN))
			continue;

		*loop_id = fcport->loop_id;

		packethdr->networkh.d.fcaddr[0] = fcport->port_name[0];
		packethdr->networkh.d.fcaddr[1] = fcport->port_name[1];

		return 1;
	}

	/* Check for broadcast or multicast packet */
	if (!memcmp(packethdr->networkh.d.na.addr, hwbroadcast_addr,
	    ETH_ALEN) || (packethdr->networkh.d.na.addr[0] & 0x01)) {
		if (IS_QLA24XX(vha->hw) || IS_QLA54XX(vha->hw) ||
		    IS_QLA25XX(vha->hw)) {
			*loop_id = BROADCAST_4G;
		} else {
			*loop_id = BROADCAST_4G;
		}

		packethdr->networkh.d.na.naa = NAA_IEEE_MAC_TYPE;
		packethdr->networkh.d.na.unused = 0;
		return 1;
	}

	ql_dbg(ql_dbg_disc, vha, 0x0,
	    "%s: ID not found for XX XX %02x %02x %02x %02x %02x %02x\n",
	    __func__,
	    packethdr->networkh.d.na.addr[0],
	    packethdr->networkh.d.na.addr[1],
	    packethdr->networkh.d.na.addr[2],
	    packethdr->networkh.d.na.addr[3],
	    packethdr->networkh.d.na.addr[4],
	    packethdr->networkh.d.na.addr[5]);

	return 0;
}

/**
 * qla2x00_ip_enable() - Create IP-driver/SCSI-driver IP connection.
 */
static int
qla2x00_ip_enable(scsi_qla_host_t *vha, struct bd_enable *enable_data)
{
	int status;

	ql_dbg(ql_dbg_disc, vha, 0x0,
	    "%s: enable adapter %ld\n", __func__, vha->host_no);

	status = 0;

	/* Verify structure size and version and adapter online */
	if (!(vha->flags.online) ||
	    (enable_data->length != BDE_LENGTH) ||
	    (enable_data->version != BDE_VERSION)) {
		ql_dbg(ql_dbg_disc, vha, 0x0,
		    "%s: incompatible structure or offline\n", __func__);
		return status;
	}

	/* Save parameters from IP driver */
	vha->ip.mtu = enable_data->mtu;
	vha->ip.header_size = enable_data->header_size;
	vha->ip.receive_buffers = enable_data->receive_buffers;
	vha->ip.max_receive_buffers = enable_data->max_receive_buffers;
	vha->ip.receive_buff_data_size = enable_data->receive_buff_data_size;
	if (test_bit(BDE_NOTIFY_ROUTINE, &enable_data->options)) {
		vha->ip.notify_routine = enable_data->notify_routine;
		vha->ip.notify_context = enable_data->notify_context;
	}
	vha->ip.send_completion_routine = enable_data->send_completion_routine;
	vha->ip.receive_packets_routine = enable_data->receive_packets_routine;
	vha->ip.receive_packets_context = enable_data->receive_packets_context;

	/* Enable RISC IP support */
	if (IS_QLA24XX(vha->hw) || IS_QLA54XX(vha->hw) ||
	    IS_QLA25XX(vha->hw))
		status = qla24xx_ip_initialize(vha);
	else
		status = 0; /* only 24xx/25xx supported */

	if (!status) {
		ql_dbg(ql_dbg_disc, vha, 0x0,
		    "%s: IP initialization failed\n", __func__);
		vha->ip.notify_routine = NULL;
	}
	return status;
}

/**
 * qla2x00_ip_disable() - Remove IP-driver/SCSI-driver IP connection.
 */
static void
qla2x00_ip_disable(scsi_qla_host_t *vha)
{
	int rval;
	static mbx_cmd_t mc;
	mbx_cmd_t *mcp = &mc;
	struct qla_hw_data *ha = vha->hw;

	ql_dbg(ql_dbg_disc, vha, 0x0,
	    "%s: disable adapter %ld\n", __func__, vha->host_no);

	/* Wait for a ready state from the adapter */
	while (!vha->flags.init_done || ha->dpc_active) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(HZ);
	}

	/* Disable IP support */
	vha->ip.flags.enable_ip = 0;

	mcp->mb[0] = MBC_DISABLE_IP;
	mcp->out_mb = MBX_0;
	mcp->in_mb = MBX_0;
	mcp->tov = 30;
	mcp->flags = 0;
	rval = qla2x00_mailbox_command(vha, mcp);
	if (rval == QL_STATUS_SUCCESS) {
		ql_dbg(ql_dbg_disc, vha, 0x0,
		    "%s: successful\n", __func__);
	} else {
		ql_dbg(ql_dbg_disc, vha, 0x0,
		    "%s: MBC_DISABLE_IP failed\n", __func__);
	}

	/* Reset IP parameters */
	vha->ip.rec_entries_in = 0;
	vha->ip.rec_entries_out = 0;
	vha->ip.notify_routine = NULL;
}

static int
qla24xx_send_packet(scsi_qla_host_t *vha, struct send_cb *scb)
{
	int i;
	uint16_t cnt;
	uint16_t loop_id;
	uint32_t handle;
	unsigned long flags;
	struct ip_cmd_entry_24xx *ipcmd_entry;
	cont_a64_entry_t *ipcmd_cont;
	struct sk_buff *skb;
	struct qla_hw_data *ha = vha->hw;
	struct req_que *req = vha->req;
	struct device_reg_24xx __iomem *reg =
	    &ha->iobase->isp24;

	skb = scb->skb;

	/* Check adapter state */
	if (!vha->flags.online)
		return QLA_FUNCTION_FAILED;

	/* Send marker if required */
	if (vha->marker_needed != 0) {
		if (qla2x00_marker(vha, ha->base_qpair,
		    0, 0, MK_SYNC_ALL) != QLA_SUCCESS) {
			printk(KERN_WARNING
			    "%s: Unable to issue marker.\n", __func__);
			return QLA_FUNCTION_FAILED;
		}
		vha->marker_needed = 0;
	}

	/* Acquire ring specific lock */
	spin_lock_irqsave(&ha->hardware_lock, flags);

	if (req->cnt < 4) {
		cnt = (uint16_t)rd_reg_dword_relaxed(&reg->req_q_out);
		if (req->ring_index < cnt)
			req->cnt = cnt - req->ring_index;
		else
			req->cnt = req->length -
			    (req->ring_index - cnt);
	}

	if (req->cnt >= 4) {
		/* Get tag handle for command */
		handle = vha->ip.current_scb_q_idx;
		for (i = 0; i < MAX_SEND_PACKETS; i++) {
			handle++;
			if (handle == MAX_SEND_PACKETS)
				handle = 0;
			if (vha->ip.active_scb_q[handle] == NULL) {
				vha->ip.current_scb_q_idx = handle;
				goto found_handle;
			}
		}
	}

	/* Low on resources, try again later */
	spin_unlock_irqrestore(&ha->hardware_lock, flags);
	printk_ratelimited(KERN_WARNING
	    "%s: Low on resources, try again later...\n", __func__);

	return QL_STATUS_RESOURCE_ERROR;

found_handle:

	/* Build ISP command packet */
	ipcmd_entry = (struct ip_cmd_entry_24xx *)req->ring_ptr;

	/* Set entry type and entry count */
	*((uint32_t *)(&ipcmd_entry->entry_type)) =
	    cpu_to_le32(IP_COMMAND_24XX | (2 << 8));

	ipcmd_entry->handle = handle;
	memset((uint32_t *)ipcmd_entry + 2, 0, REQUEST_ENTRY_SIZE - 8);

	/* Get destination loop ID for packet */
	if (!qla2x00_get_ip_loopid(vha, scb->header, &loop_id)) {
		/* Failed to get loop ID, convert packet to ARP */
		if (qla2x00_convert_to_arp(vha, scb)) {
			loop_id = BROADCAST_4G;
		} else {
			spin_unlock_irqrestore(&ha->hardware_lock, flags);
			printk(KERN_WARNING
			    "%s: Unable to determine loop id for "
			    "destination.\n", __func__);
			return QLA_FUNCTION_FAILED;
		}
	}

	/* Default five second firmware timeout */
	ipcmd_entry->nport_handle = cpu_to_le16(loop_id);
	ipcmd_entry->timeout = cpu_to_le16(5);
	ipcmd_entry->dseg_count = cpu_to_le16(2);

	ipcmd_entry->control_flags = cpu_to_le16(BIT_0);
	ipcmd_entry->fhdr_control_flags = cpu_to_le16(BIT_4 | BIT_5);
	ipcmd_entry->byte_count =
	    cpu_to_le32(skb->len + sizeof(struct packet_header));

	scb->skb_data_dma = dma_map_single(&ha->pdev->dev, skb->data,
	    skb->len, DMA_TO_DEVICE);
	ipcmd_entry->dseg_0_address[0] = cpu_to_le32(LSD(scb->header_dma));
	ipcmd_entry->dseg_0_address[1] = cpu_to_le32(MSD(scb->header_dma));
	ipcmd_entry->dseg_0_length =
	    cpu_to_le32(sizeof(struct packet_header));

	/* Adjust ring index. */
	req->ring_index++;
	if (req->ring_index == req->length) {
		req->ring_index = 0;
		req->ring_ptr = req->ring;
	} else
		req->ring_ptr++;
	req->cnt--;

	/* Build continuation packet */
	ipcmd_cont = (cont_a64_entry_t *)req->ring_ptr;
	memset(ipcmd_cont, 0, REQUEST_ENTRY_SIZE);
	*((uint32_t *)(&ipcmd_cont->entry_type)) =
	    cpu_to_le32(CONTINUE_A64_TYPE);

	put_unaligned_le64(scb->skb_data_dma, &ipcmd_cont->dsd[0].address);
	put_unaligned_le32(skb->len, &ipcmd_cont->dsd[0].length);
	wmb();

	/* Adjust ring index. */
	req->ring_index++;
	if (req->ring_index == req->length) {
		req->ring_index = 0;
		req->ring_ptr = req->ring;
	} else
		req->ring_ptr++;
	req->cnt--;

	vha->ip.ipreq_cnt++;
	vha->ip.active_scb_q[handle] = scb;

	/* Set chip new ring index. */
	wrt_reg_dword(&reg->req_q_in, req->ring_index);
	rd_reg_dword_relaxed(&reg->req_q_in);	/* PCI Posting. */

	spin_unlock_irqrestore(&ha->hardware_lock, flags);

	return QL_STATUS_SUCCESS;
}

/**
 * qla2x00_tx_timeout() - Handle transmission timeout.
 */
static int
qla2x00_tx_timeout(scsi_qla_host_t *vha)
{
	printk(KERN_WARNING
	    "%s: A transmission timeout occurred - aborting ISP\n", __func__);
	set_bit(ISP_ABORT_NEEDED, &vha->dpc_flags);

	return QL_STATUS_SUCCESS;
}

/**
 * qla2x00_ip_inquiry() - Discover IP-capable adapters.
 */
int
qla2x00_ip_inquiry(uint16_t adapter_num, void *inq_ptr)
{
	struct bd_inquiry *inq_data = inq_ptr;
	int found;
	scsi_qla_host_t *vha;
	int instance = 0;

	/* Verify structure size and version */
	if ((inq_data->length != BDI_LENGTH) ||
	    (inq_data->version != BDI_VERSION)) {
		pr_warn("%s: incompatible structure\n", __func__);
		return 0;
	}

	/* Find the specified host adapter */
	found = 0;

	read_lock(&qla_hostlist_lock);
	list_for_each_entry(vha, &qla_hostlist, ip_list) {
		if (instance++ == adapter_num) {
			found++;
			break;
		}
	}
	read_unlock(&qla_hostlist_lock);

	if (!found)
		return 0;
	if (!vha->flags.online)
		return 0;

	ql_dbg(ql_dbg_disc, vha, 0x0,
	    "%s: found adapter %d\n", __func__, adapter_num);

	/* Allocate RISC receive queue */
	{
		vha->ip.risc_rec_q = dma_alloc_coherent(
		    &vha->hw->pdev->dev,
		    IP_BUFFER_QUEUE_DEPTH * sizeof(struct risc_rec_entry),
		    &vha->ip.risc_rec_q_dma, GFP_KERNEL);
		if (vha->ip.risc_rec_q == NULL) {
			ql_dbg(ql_dbg_disc, vha, 0x0,
			    "%s: risc_rec_q alloc failed\n", __func__);
			return 0;
		}
		memset(vha->ip.risc_rec_q, 0, IP_BUFFER_QUEUE_DEPTH *
		    sizeof(struct risc_rec_entry));
	}

	/* Return inquiry data to backdoor IP driver */
	set_bit(BDI_IP_SUPPORT, &inq_data->options);
	if (vha->hw->flags.enable_64bit_addressing)
		set_bit(BDI_64BIT_ADDRESSING, &inq_data->options);
	inq_data->ha = vha;
	inq_data->risc_rec_q = vha->ip.risc_rec_q;
	inq_data->risc_rec_q_size = IP_BUFFER_QUEUE_DEPTH;
	inq_data->link_speed = vha->hw->link_data_rate;
	memcpy(inq_data->port_name, vha->ip.ip_port_name, WWN_SIZE);
	inq_data->pdev = vha->hw->pdev;
	inq_data->ip_enable_routine = qla2x00_ip_enable;
	inq_data->ip_disable_routine = qla2x00_ip_disable;
	if (IS_QLA24XX(vha->hw) || IS_QLA54XX(vha->hw) ||
	    IS_QLA25XX(vha->hw)) {
		set_bit(BDI_64BIT_ADDRESSING, &inq_data->options);
		inq_data->ip_add_buffers_routine = qla24xx_add_buffers;
		inq_data->ip_send_packet_routine = qla24xx_send_packet;
	} else {
		return 0; /* only 24xx/25xx supported */
	}
	inq_data->ip_tx_timeout_routine = qla2x00_tx_timeout;

	return 1;
}
EXPORT_SYMBOL_GPL(qla2x00_ip_inquiry);
