const Constants = require('./constants.js');
const utils = require('./utils.js');

class BlufiProtocol {

    constructor() {
        // 设备连接信息
        this.deviceId = null;
        this.serviceId = null;
        this.writeCharId = null;
        this.notifyCharId = null;

        // 协议状态
        this.sequence = 0;
        this.isConnected = false;
        this.isNegotiated = false;
        this.debugMode = false;

        // 是否分包
        this.flagEnd = false;
        this.bleData = [];

        // 回调函数
        this.callbacks = {

            onConnected: null,
            onDisconnected: null,
            onWifiListReceived: null,
            onWifiStatusChanged: null,
            onError: null,
            onLog: null,
            onNegotiationComplete: null,
            onVersionReceived: null,
            onCustomData: null,
            onAckRequired: null
        };
    }

    /**
     * 设置回调函数
     */
    setCallback(type, callback) {
        if (this.callbacks.hasOwnProperty(type)) {
            this.callbacks[type] = callback;
        }
    }

    /**
     * 重置状态
     */
    resetState() {
        this.sequence = 0;
        this.isConnected = false;
        this.isNegotiated = false;
        this.buffer = [];
        this.bleData = [];
        this.flagEnd = false;
        this._rxSequence = null;
        this._lastFrame = null;
        this._fragment = null;
    }


    /**
     * 
     * @param {*} isConnected 蓝牙连接状态
     */
    onBlufiConnectionStateChange(isConnected) {
        this.isConnected = isConnected;
        if (isConnected) {} else {
            this.resetState()
        }
    }

    // ========== 核心数据包构建方法 ==========

    /**
     * 构建 BLUFI 数据包（基于 ESP-IDF 定义）
     * 格式: [type+subtype][frame control][sequence][length][data...]
     */
    buildPacket(frameType, subtype, data) {
        const dataLength = data ? data.length : 0;
        if (dataLength > 255) throw new Error("BluFi payload exceeds one-byte length");
        const sequence = this.getNextSequence();

        // 使用 Constants.BLUFI_BUILD_TYPE 宏构建类型+子类型字节
        const typeSubtypeByte = Constants.BLUFI_BUILD_TYPE(frameType, subtype);

        // 数据包结构
        const packet = new Uint8Array(4 + dataLength);

        packet[0] = typeSubtypeByte; // 类型+子类型
        packet[1] = 0; // 控制帧
        packet[2] = sequence; // 序列号
        packet[3] = dataLength; // 数据长度

        if (data && dataLength > 0) {
            packet.set(data, 4); // 数据内容
        }

        // 调试信息
        // const typeStr = Constants.BLUFI_TYPE_IS_CTRL(typeSubtypeByte) ? '控制帧' : '数据帧';
        // const subtypeValue = Constants.BLUFI_GET_SUBTYPE(typeSubtypeByte);

        // this.log('构建完整数据:', Array.from(packet));
        // this.log(`构建数据包: ${typeStr}, 子类型=0x${subtypeValue.toString(16)}, 序列=${sequence}, 长度=${dataLength}`);

        // Never log packet bodies: they can contain Wi-Fi credentials.

        return packet;
    }

    /**
     * 解析接收到的数据包
     */
    parsePacket(data) {
        if (data.length < 4) throw new Error('BluFi header truncated');
        const typeSubtypeByte = data[0];
        const frameCtrl = data[1];
        const sequence = data[2];
        const length = data[3];
        if (frameCtrl & 0x01) throw new Error('Encrypted BluFi frames require a supported secure client');
        const checkLength = (frameCtrl & 0x02) ? 2 : 0;
        if (data.length !== 4 + length + checkLength) throw new Error('BluFi length mismatch');
        if (checkLength) {
            let crc = 0xffff; // esp_crc16_be(0, seq + length + plaintext payload)
            for (const value of data.slice(2, 4 + length)) {
                crc ^= value << 8;
                for (let bit = 0; bit < 8; bit++) crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 0xffff;
            }
            crc = (~crc) & 0xffff;
            if (crc !== (data[4 + length] | (data[5 + length] << 8))) throw new Error('BluFi checksum mismatch');
        }
        const payload = data.slice(4, 4 + length);

        const frameType = Constants.BLUFI_GET_TYPE(typeSubtypeByte);
        const subtype = Constants.BLUFI_GET_SUBTYPE(typeSubtypeByte);

        return {
            frameType,
            subtype,
            sequence,
            frameCtrl,
            length,
            payload,
            typeSubtypeByte,
            isCtrlFrame: Constants.BLUFI_TYPE_IS_CTRL(typeSubtypeByte),
            isDataFrame: Constants.BLUFI_TYPE_IS_DATA(typeSubtypeByte)
        };
    }

    // ========== BLUFI 命令方法 ==========

    /**
     * 发送协商请求（数据帧，子类型 NEG）
     */
    async sendNegotiation() {
        this.handleError('安全协商不可用', new Error('This client does not implement DH/AES negotiation'));
        return false;
    }

    getBlufiBuildPacketGetNegotitionData() {
        throw new Error('This client does not implement DH/AES negotiation');
    }

    /**
     * 
     * @returns 
     */
    getBlufiBuildPacketGetWiFiStatus() {
        const packetStatus = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 控制帧
            Constants.BLUFI_CTRL_SUBTYPE.GET_WIFI_STATUS, // 获取WiFi状态
            null // 无数据
        );
        return (new Uint8Array(packetStatus)).buffer;
    }

    /**
     * 设置 SSID（数据帧，子类型 STA_SSID）
     */
    getBlufiBuildPacketSetSSID(ssid) {
        const ssidBytes = this.stringToBytes(ssid);
        const packetSSID = this.buildPacket(
            Constants.BLUFI_TYPE.DATA, // 数据帧
            Constants.BLUFI_DATA_SUBTYPE.STA_SSID,
            ssidBytes
        );
        return (new Uint8Array(packetSSID)).buffer;
    }

    /**
     * 设置密码（数据帧，子类型 STA_PASSWD）
     */
    getBlufiBuildPacketSetPassword(password) {
        const passwordBytes = this.stringToBytes(password);
        const packetPWD = this.buildPacket(
            Constants.BLUFI_TYPE.DATA, // 数据帧
            Constants.BLUFI_DATA_SUBTYPE.STA_PASSWD,
            passwordBytes
        );
        return (new Uint8Array(packetPWD)).buffer;
    }


    /**
     * 连接到 AP（数据帧，子类型 CONN_TO_AP）
     * @returns 
     */
    getBlufiBuildPacketSetConnectAP() {
        const packetStartConn = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 数据帧
            Constants.BLUFI_CTRL_SUBTYPE.CONN_TO_AP,
            null
        );
        return (new Uint8Array(packetStartConn)).buffer;
    }


    /**
     * 设置 STA 模式（控制帧，子类型 SET_WIFI_OPMODE）
     * @returns 
     */
    getBlufiBuildPacketSetOpModeSTA() {
        const opModeData = new Uint8Array([Constants.WIFI_OP_MODE.STA]);
        const packetSetStaMode = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 控制帧
            Constants.BLUFI_CTRL_SUBTYPE.SET_WIFI_OPMODE,
            opModeData
        );
        return (new Uint8Array(packetSetStaMode)).buffer;
    }


    /**
     * 获取版本信息（控制帧，子类型 GET_VERSION）
     */
    getBlufiBuildPacketGetVersion() {
        const packet = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 控制帧
            Constants.BLUFI_CTRL_SUBTYPE.GET_VERSION, // 获取版本
            null // 无数据
        );
        return (new Uint8Array(packet)).buffer;
    }

    /**
     * 获取 WiFi 列表信息（控制帧，子类型 GET_WIFI_LIST）
     */
    getBlufiBuildPacketGetScanWiFiList() {
        const packet = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 控制帧
            Constants.BLUFI_CTRL_SUBTYPE.GET_WIFI_LIST, // 获取WiFi列表
            null // 无数据
        );
        return (new Uint8Array(packet)).buffer;
    }

    /**
     * 发送自定义数据（数据帧，子类型 CUSTOM_DATA)
     */
    getBlufiBuildPacketGetCustomData(data) {
        const packet = this.buildPacket(
            Constants.BLUFI_TYPE.DATA, // 数据帧
            Constants.BLUFI_DATA_SUBTYPE.CUSTOM_DATA, // 发送自定义数据 
            data //数据
        );
        return (new Uint8Array(packet)).buffer;
    }


    /**
     * 设置 WiFi 操作模式（控制帧，子类型 SET_WIFI_OPMODE）
     */
    async getBlufiBuildPacketSetWifiOpMode(opMode) {
        this.log(`设置WiFi操作模式: ${opMode}`);
        const opModeData = new Uint8Array([opMode]);
        const packet = this.buildPacket(
            Constants.BLUFI_TYPE.CTRL, // 控制帧
            Constants.BLUFI_CTRL_SUBTYPE.SET_WIFI_OPMODE, // 设置WiFi操作模式
            opModeData
        );
        return (new Uint8Array(packet)).buffer;
    }

    // ========== 数据处理方法 ==========

    /**
     * 处理接收到的数据
     */
    handleNotification(arrayBuffer) {
        try {
            const data = new Uint8Array(arrayBuffer);
            const parsed = this.parsePacket(data);
            const signature = Array.from(data).join(',');
            if (parsed.sequence === this._rxSequence && signature === this._lastFrame) return;
            if (this._rxSequence != null && parsed.sequence !== ((this._rxSequence + 1) & 0xff)) {
                throw new Error('BluFi receive sequence mismatch');
            }
            this._rxSequence = parsed.sequence;
            this._lastFrame = signature;
            if (this._fragment && Date.now() - this._fragment.updated > 10000) {
                throw new Error('BluFi fragment timed out');
            }
            let payload = parsed.payload;
            if (parsed.frameCtrl & 0x10) {
                if (payload.length < 3) throw new Error('BluFi fragment header truncated');
                const remaining = payload[0] | (payload[1] << 8);
                const part = payload.slice(2);
                if (!this._fragment) {
                    if (remaining > 16384 || remaining <= part.length) throw new Error('BluFi fragment length invalid');
                    this._fragment = { type: parsed.typeSubtypeByte, total: remaining, bytes: [], updated: Date.now() };
                }
                const fragment = this._fragment;
                if (fragment.type !== parsed.typeSubtypeByte ||
                    remaining !== fragment.total - fragment.bytes.length || part.length >= remaining) {
                    throw new Error('BluFi fragment continuity mismatch');
                }
                fragment.bytes.push(...part);
                fragment.updated = Date.now();
                if ((parsed.frameCtrl & 0x08) && this.callbacks.onAckRequired) this.callbacks.onAckRequired(parsed.sequence);
                return;
            }
            if (this._fragment) {
                const fragment = this._fragment;
                if (fragment.type !== parsed.typeSubtypeByte || fragment.bytes.length + payload.length !== fragment.total) {
                    throw new Error('BluFi final fragment mismatch');
                }
                payload = Uint8Array.from(fragment.bytes.concat(Array.from(payload)));
                this._fragment = null;
            }
            if ((parsed.frameCtrl & 0x08) && this.callbacks.onAckRequired) this.callbacks.onAckRequired(parsed.sequence);
            if (parsed.isCtrlFrame) this.handleCtrlFrame(parsed.subtype, payload, parsed.sequence);
            else if (parsed.isDataFrame) this.handleDataFrame(parsed.subtype, payload, parsed.sequence, payload);
            else throw new Error('Unknown BluFi frame type');
        } catch (error) {
            this._fragment = null;
            this.handleError('处理通知数据失败', error);
        }
    }

    /** Fragment to the negotiated ATT payload, reserving continuation sequence numbers. */
    fragmentPacket(arrayBuffer, maxWrite = 20) {
        const packet = new Uint8Array(arrayBuffer);
        if (packet.length < 4 || packet.length !== packet[3] + 4 || maxWrite < 7) throw new Error('Invalid outgoing BluFi packet');
        const frames = [];
        let remaining = packet.slice(4);
        let first = true;
        while (remaining.length + 4 > maxWrite) {
            const size = Math.min(maxWrite - 6, 253);
            const frame = new Uint8Array(size + 6);
            frame.set([packet[0], 0x10, first ? packet[2] : this.getNextSequence(), size + 2,
                remaining.length & 0xff, remaining.length >> 8]);
            frame.set(remaining.slice(0, size), 6);
            frames.push(frame.buffer);
            remaining = remaining.slice(size);
            first = false;
        }
        const final = new Uint8Array(remaining.length + 4);
        final.set([packet[0], 0, first ? packet[2] : this.getNextSequence(), remaining.length]);
        final.set(remaining, 4);
        frames.push(final.buffer);
        return frames;
    }

    /**
     * 处理控制帧
     */
    handleCtrlFrame(subtype, payload, sequence) {
        this.log(`处理控制帧响应: 子类型=0x${subtype.toString(16)}`);

        // 控制帧通常不需要处理payload，除非是错误响应
        switch (subtype) {
            case Constants.BLUFI_CTRL_SUBTYPE.ACK:
                this.log('收到ACK确认');
                break;

            case Constants.BLUFI_CTRL_SUBTYPE.GET_WIFI_LIST:
                // 注意: WiFi列表数据是通过数据帧返回的，不是控制帧
                this.log('WiFi列表请求已确认');
                break;

            case Constants.BLUFI_CTRL_SUBTYPE.GET_WIFI_STATUS:
                this.log('WiFi状态请求已确认');
                break;

            case Constants.BLUFI_CTRL_SUBTYPE.GET_VERSION:
                this.log('版本请求已确认');
                break;

            default:
                this.log(`未处理的控制帧子类型: 0x${subtype.toString(16)}`);
        }
    }

    /**
     * 处理数据帧
     */
    handleDataFrame(subtype, payload, sequence, completedata) {
        this.log(`处理数据帧: 子类型=0x${subtype.toString(16)}`);
        switch (subtype) {
            case Constants.BLUFI_DATA_SUBTYPE.NEG:
                this.handleNegotiationResponse(payload);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.WIFI_LIST:
                this.handleWifiList(payload, completedata);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.WIFI_REP:
                this.handleWifiReport(payload, completedata);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.REPLY_VERSION:
                this.handleVersionResponse(payload);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.ERROR_INFO:
                this.handleErrorInfo(payload);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.STA_CONN_RSSI:
                this.handleConnectionRSSI(payload);
                break;

            case Constants.BLUFI_DATA_SUBTYPE.CUSTOM_DATA:
                try {
                    const text = this.bytesToString(payload);
                    this.log(`自定义数据长度: ${payload.length}`);
                    if (this.callbacks.onCustomData) {
                        this.callbacks.onCustomData(text, payload);
                    }
                } catch (e) {
                    this.handleError('处理自定义数据失败', e);
                }
                break;

            default:
                this.log(`未处理的数据帧子类型: 0x${subtype.toString(16)}`);

        }
    }

    // ========== 响应处理方法 ==========

    /**
     * 处理协商响应
     */
    handleNegotiationResponse(payload) {
        // Receiving a negotiation packet is not proof that DH/AES succeeded.
        this.isNegotiated = false;
        this.handleError('安全协商不可用', new Error('This client does not implement DH/AES negotiation'));
    }

    /**
     * 解析WiFi列表数据
     */
    parseWifiList(arr, totalLength) {
        const source = Array.from(arr || [], value =>
            typeof value === 'string' ? parseInt(value, 16) : Number(value)
        );
        const limit = Math.min(Number(totalLength) || source.length, source.length);
        const result = [];
        const seen = Object.create(null);
        let offset = 0;

        while (offset < limit) {
            const len = source[offset];
            if (!Number.isFinite(len) || len < 1) {
                offset += 1;
                continue;
            }
            const end = offset + 1 + len;
            if (end > limit) break;

            const rssiByte = source[offset + 1] & 0xFF;
            const rssi = rssiByte >= 128 ? rssiByte - 256 : rssiByte;
            const nameData = source.slice(offset + 2, end);
            let ssid = '';
            try {
                ssid = decodeURIComponent(nameData.map(byte =>
                    '%' + (byte & 0xFF).toString(16).padStart(2, '0')
                ).join(''));
            } catch (error) {
                ssid = String.fromCharCode(...nameData);
            }
            ssid = ssid.replace(/\0+$/g, '');
            if (ssid && !seen[ssid]) {
                seen[ssid] = true;
                result.push({ ssid, rssi });
            }
            offset = end;
        }

        return result;
    }
    /**
     * 处理WiFi列表
     */
    handleWifiList(payload, completedata) {
        try {
            this.log(`completedata 长度： ${completedata.length} `);
            const wifiList = this.parseWifiList(completedata, completedata.length)
            this.log(`解析到 ${wifiList.length} 个WiFi网络`);
            if (this.callbacks.onWifiListReceived) {
                this.callbacks.onWifiListReceived(wifiList);
            }
        } catch (error) {
            this.handleError('处理WiFi列表失败', error);
        }
    }


    /**
     * 处理WiFi状态报告
     */
    isReasonValid(reason) {
        return ((reason >= 0 && reason <= 24) || (reason == 53) || (reason >= 200 && reason <= 207));
    }

    isRssiValid(rssi) {
        /* define rssi -128 as N/A */
        return (rssi > -128 && rssi <= 127);
    }

    getWiFiStatusEndInfo(mConnectionEndReason, mConnectionRssi) {
        let msg = '';
        const mConnectionRssiLimit = -60;
        msg = ("Reason code: ") + (this.isReasonValid(mConnectionEndReason) ? mConnectionEndReason : "N/A") + (", ");
        msg = msg + ("Rssi: ") + (this.isRssiValid(mConnectionRssi) ? mConnectionRssi : "N/A") + ("\n");
        if (mConnectionEndReason == Constants.WIFI_REASON.WIFI_REASON_NO_AP_FOUND) {
            msg = msg + ("NO AP FOUND") + ("\n");
        } else if (mConnectionEndReason == Constants.WIFI_REASON.WIFI_REASON_CONNECTION_FAIL) {
            msg = msg + ("AP IN BLACKLIST, PLEASE RETRY") + ("\n");
        } else if (this.isRssiValid(mConnectionRssi)) {
            if (mConnectionRssi < mConnectionRssiLimit) {
                msg = msg + ("RSSI IS TOO LOW") + ("\n");
            } else if (mConnectionEndReason == Constants.WIFI_REASON.WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                mConnectionEndReason == Constants.WIFI_REASON.WIFI_REASON_HANDSHAKE_TIMEOUT) {
                msg = msg + ("WRONG PASSWORD") + ("\n");
            }
        }

        return msg;
    }

    handleWifiReport(payload, completedata) {
        // Reports may contain credential TLVs; do not dump their bytes.
        try {
            let descReport = 'OpMode: ';
            if (payload.length >= 3) {
                const opMode = payload[0];
                const staConnStatus = payload[1];
                const softapConnNum = payload[2];
                let rssi = -1;
                let disConnectReason = -1;

                const handleAfterData = utils.parseTLVWithLoop(payload.slice(3))
                handleAfterData.forEach(({
                    type,
                    length,
                    data
                }) => {
                    //this.log(`循环拿到数值: Type=${type}`);
                    switch (type) {
                        case Constants.BLUFI_DATA_SUBTYPE.STA_CONN_END_REASON:
                            disConnectReason = data;
                            this.log(`WiFi状态报告: 断开连接错误码=${disConnectReason}`);
                            break;
                        case Constants.BLUFI_DATA_SUBTYPE.STA_CONN_RSSI:
                            rssi = data - 256;
                            this.log(`WiFi状态报告: Rssi=${rssi}`);
                            break;
                        default:
                            break;
                    }
                })

                switch (opMode) {
                    case Constants.WIFI_OP_MODE.NULL:
                        descReport = descReport + 'NULL';
                        break;
                    case Constants.WIFI_OP_MODE.STA:
                        descReport = descReport + 'station';
                        break;
                    case Constants.WIFI_OP_MODE.SOFTAP:
                        descReport = descReport + 'softap';
                        break;
                    case Constants.WIFI_OP_MODE.SOFTAP_STA:
                        descReport = descReport + 'station/softap';
                        break
                    default:
                        break;
                }
                descReport = descReport + '\r\n';

                switch (opMode) {
                    case Constants.WIFI_OP_MODE.STA:
                    case Constants.WIFI_OP_MODE.SOFTAP_STA:
                        if (staConnStatus == Constants.WIFI_STATUS.STA_CONN_SUCCESS) {
                            descReport = descReport + ("Station connect Wi-Fi now, got IP\n");
                        } else if (staConnStatus == Constants.WIFI_STATUS.STA_CONN_NO_IP) {
                            descReport = descReport + ("Station connect Wi-Fi now, no IP found\n");
                        } else if (staConnStatus == Constants.WIFI_STATUS.STA_CONN_FAIL) {
                            descReport = descReport + ("Station disconnect Wi-Fi now\n");
                            //补充具体的原因描述
                            descReport = descReport + (this.getWiFiStatusEndInfo(disConnectReason, rssi));
                        } else {
                            descReport = descReport + ("Station is connecting WiFi now\n");
                            // info.append(getConnectingInfo());
                        }
                        // if (mStaBSSID != null) {
                        //     descReport = descReport + ("Station connect Wi-Fi bssid: ").append(mStaBSSID).append('\n');
                        // }
                        // if (mStaSSID != null) {
                        //     descReport = descReport + ("Station connect Wi-Fi ssid: ").append(mStaSSID).append('\n');
                        // }
                        // if (mStaPassword != null) {
                        //     descReport = descReport + ("Station connect Wi-Fi password: ").append(mStaPassword).append('\n');
                        // }
                        break;
                }


                this.log(`WiFi状态解析报告:\n `, descReport);

                const status = {
                    opMode: opMode,
                    staConnStatus: staConnStatus,
                    softapConnNum: softapConnNum,
                    // 兼容旧页面字段名
                    conn: staConnStatus,
                    status: staConnStatus,
                    staBssid: '',
                    staSsid: '',
                    staIp: ''
                };

                // ESP BluFi extra_info 为 TLV：type + len + value
                const tlvs = utils.parseTLVWithLoop(payload.slice(3));
                tlvs.forEach(({ type, data }) => {
                    if (type === Constants.BLUFI_DATA_SUBTYPE.STA_BSSID && data && data.length >= 6) {
                        status.staBssid = Array.from(data.slice(0, 6)).map(b =>
                            b.toString(16).padStart(2, '0')
                        ).join(':');
                    } else if (type === Constants.BLUFI_DATA_SUBTYPE.STA_SSID && data) {
                        status.staSsid = this.bytesToString(data);
                    } else if (type === Constants.BLUFI_DATA_SUBTYPE.STA_PASSWD && data && data.length) {
                        const pass = this.bytesToString(data);
                        if (/^\d{1,3}(\.\d{1,3}){3}$/.test(pass)) {
                            status.staIp = pass;
                        }
                    } else if (type === Constants.BLUFI_DATA_SUBTYPE.STA_CONN_END_REASON && data && data.length) {
                        status.reason = data[0];
                    } else if (type === Constants.BLUFI_DATA_SUBTYPE.STA_CONN_RSSI && data && data.length) {
                        status.rssi = data[0] - 256;
                    }
                });

                this.log(`WiFi状态报告: 模式=${opMode}, 连接状态=${staConnStatus}, SSID=${status.staSsid}`);

                if (this.callbacks.onWifiStatusChanged) {
                    this.callbacks.onWifiStatusChanged(status);
                }
            }
        } catch (error) {
            this.handleError('处理WiFi报告失败', error);
        }
    }

    /**
     * 处理版本响应
     */
    handleVersionResponse(payload) {
        try {
            if (payload.length > 0) {
                const BTC_BLUFI_GREAT_VER = payload[0];
                const BTC_BLUFI_SUB_VER = payload[1];
                const version = BTC_BLUFI_GREAT_VER + '.' + BTC_BLUFI_SUB_VER;
                // this.log(`设备版本: ${version}`);
                if (this.callbacks.onVersionReceived) {
                    this.callbacks.onVersionReceived(version);
                }
            }
        } catch (error) {
            this.handleError('处理版本响应失败', error);
        }
    }

    /**
     * 处理错误信息
     */
    handleErrorInfo(payload) {
        try {
            if (payload.length > 0) {
                const errorCode = payload[0];
                const errorMsg = this.getErrorDescription(errorCode);
                this.log(`设备报告错误: 代码=0x${errorCode.toString(16)}, 描述=${errorMsg}`);

                if (this.callbacks.onError) {
                    this.callbacks.onError(`设备错误: ${errorMsg}`, {
                        code: errorCode
                    });
                }
            }
        } catch (error) {
            this.handleError('处理错误信息失败', error);
        }
    }

    /**
     * 处理连接RSSI
     */
    handleConnectionRSSI(payload) {
        try {
            if (payload.length > 0) {
                const rssi = payload[0] - 256; // 转换为负数
                this.log(`连接RSSI: ${rssi} dBm`);
            }
        } catch (error) {
            this.handleError('处理连接RSSI失败', error);
        }
    }

    // ========== 工具方法 ==========

    /**
     * 获取下一个序列号
     */
    getNextSequence() {
        const seq = this.sequence;
        this.sequence = (this.sequence + 1) % 256;
        return seq;
    }

    /**
     * 字符串转字节数组
     */
    stringToBytes(str) {
        const bytes = [];
        for (const character of String(str)) {
            let code = character.codePointAt(0);
            if (code >= 0xd800 && code <= 0xdfff) code = 0xfffd;
            if (code < 0x80) bytes.push(code);
            else if (code < 0x800) bytes.push(0xc0 | (code >> 6), 0x80 | (code & 63));
            else if (code < 0x10000) bytes.push(0xe0 | (code >> 12), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
            else bytes.push(0xf0 | (code >> 18), 0x80 | ((code >> 12) & 63), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
        }
        return Uint8Array.from(bytes);
    }

    bytesToString(bytes) {
        try {
            return decodeURIComponent(Array.from(bytes, value => '%' + value.toString(16).padStart(2, '0')).join(''));
        } catch (error) {
            return Array.from(bytes, value => String.fromCharCode(value)).join('');
        }
    }

    /**
     * 获取认证模式名称
     */
    getAuthModeName(authMode) {
        const names = {
            [Constants.WIFI_AUTH_MODE.OPEN]: '开放',
            [Constants.WIFI_AUTH_MODE.WEP]: 'WEP',
            [Constants.WIFI_AUTH_MODE.WPA_PSK]: 'WPA',
            [Constants.WIFI_AUTH_MODE.WPA2_PSK]: 'WPA2',
            [Constants.WIFI_AUTH_MODE.WPA_WPA2_PSK]: 'WPA/WPA2',
            [Constants.WIFI_AUTH_MODE.WPA2_ENTERPRISE]: '企业版',
            [Constants.WIFI_AUTH_MODE.WPA3_PSK]: 'WPA3',
            [Constants.WIFI_AUTH_MODE.WPA2_WPA3_PSK]: 'WPA2/WPA3'
        };

        return names[authMode] || `未知(0x${authMode.toString(16)})`;
    }

    /**
     * 获取信号强度描述
     */
    getSignalStrength(rssi) {
        if (rssi > -50) return '极强';
        if (rssi > -60) return '强';
        if (rssi > -70) return '中等';
        if (rssi > -80) return '弱';
        return '极弱';
    }

    /**
     * 获取错误描述
     */
    getErrorDescription(errorCode) {
        const errors = {
            0x00: '成功',
            0x01: '协商失败',
            0x02: '校验失败',
            0x03: '解密失败',
            0x04: '数据包格式错误',
            0x05: '不支持的安全模式',
            0x06: '序列号错误',
            0x07: '数据长度错误',
            0x08: '操作失败',
            0x09: '内存不足',
            0x0A: '参数错误',
            0x0B: 'WiFi连接失败',
            0x0C: 'WiFi断开失败',
            0x0D: '获取WiFi列表失败',
            0x0E: '获取WiFi状态失败',
            0x0F: '未知错误'
        };

        return errors[errorCode] || `未知错误(0x${errorCode.toString(16)})`;
    }

    /**
     * 记录日志
     */
    log(message, data = null) {
        const timestamp = new Date().toLocaleTimeString();
        const logMessage = `[${timestamp}] ${message}`;
        if (this.debugMode) console.log(logMessage, data || '');
        if (this.callbacks.onLog) {
            this.callbacks.onLog(message, data);
        }
    }

    /**
     * 错误处理
     */
    handleError(message, error) {
        const errorMsg = `${message}: ${error.message || error}`;
        this.log(`错误: ${errorMsg}`);

        if (this.callbacks.onError) {
            this.callbacks.onError(errorMsg, error);
        }
    }

    /**
     * 休眠函数
     */
    sleep(ms) {
        return new Promise(resolve => setTimeout(resolve, ms));
    }
}

// 导出类
module.exports = BlufiProtocol;
