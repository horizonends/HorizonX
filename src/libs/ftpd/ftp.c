/*
 FTP Server for STM32-E407 and ChibiOS
 Copyright (C) 2015 Jean-Michel Gallego

 See readme.txt for information

 Licensed under the Apache License, Version 2.0 (the "License");
 you may not use this file except in compliance with the License.
 You may obtain a copy of the License at

 http://www.apache.org/licenses/LICENSE-2.0

 Unless required by applicable law or agreed to in writing, software
 distributed under the License is distributed on an "AS IS" BASIS,
 WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 See the License for the specific language governing permissions and
 limitations under the License.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include "ftp.h"
#include "ftp_server.h"
#include "ftp_file.h"
#include "lwip/opt.h"
#include "lwip/api.h"
#include "lwip/sys.h"
#include <handleapi.h>
#include <synchapi.h>


// static variables
static const char *no_conn_allowed = "421 No more connections allowed\r\n";
static server_stru_t ftp_links[FTP_NBR_CLIENTS];
static SRWLOCK ftp_lock = SRWLOCK_INIT;
static bool ftp_enabled, ftp_running;

static bool listening(void)
{
	AcquireSRWLockExclusive(&ftp_lock);
	bool enabled = ftp_enabled;
	ReleaseSRWLockExclusive(&ftp_lock);
	return enabled;
}

static void release_client(server_stru_t *client)
{
	netconn_delete(client->ftp_connection);
	AcquireSRWLockExclusive(&ftp_lock);
	client->ftp_connection = NULL;
	ReleaseSRWLockExclusive(&ftp_lock);
}

static void ftp_task(void *param)
{
	server_stru_t *ftp = param;
	ftp->ftp_data.ftp_con_num = ftp->number;
	FTP_PRINTF("FTP %d connected\r\n", ftp->number);
	ftp_service(ftp->ftp_connection, &ftp->ftp_data);
	FTP_PRINTF("FTP %d disconnected\r\n", ftp->number);
	release_client(ftp);
}

static void start_client(struct netconn *conn)
{
	server_stru_t *client = NULL;
	AcquireSRWLockExclusive(&ftp_lock);
	bool enabled = ftp_enabled;
	for (uint8_t i = 0; enabled && i < FTP_NBR_CLIENTS; ++i)
	{
		if (ftp_links[i].ftp_connection) continue;
		client = &ftp_links[i];
		client->number = i;
		client->ftp_connection = conn;
		break;
	}
	ReleaseSRWLockExclusive(&ftp_lock);

	if (!client)
	{
		if (enabled)
			netconn_write(conn, no_conn_allowed, strlen(no_conn_allowed), NETCONN_COPY);
		netconn_delete(conn);
		return;
	}
	snprintf(client->task_name, sizeof(client->task_name), "ftp_task_%u", (unsigned)client->number);
	sys_thread_t thread = sys_thread_new(client->task_name, ftp_task, client,
	                                     DEFAULT_THREAD_STACKSIZE, DEFAULT_THREAD_PRIO);
	if (thread)
		CloseHandle(thread);
	else
		release_client(client);
}

/* Only this worker ever touches the listening netconn. A nonblocking accept
 * lets Stop wake it without closing a socket owned by another thread. */
static bool serve(void)
{
	struct netconn *listener = netconn_new(NETCONN_TCP);
	if (!listener) return false;
	bool ok = netconn_bind(listener, NULL, FTP_SERVER_PORT) == ERR_OK &&
	          netconn_listen(listener) == ERR_OK;
	if (ok) netconn_set_nonblocking(listener, 1);
	while (ok && listening())
	{
		struct netconn *client;
		err_t err = netconn_accept(listener, &client);
		if (err == ERR_OK)
			start_client(client);
		else if (err == ERR_CLSD || err == ERR_CONN || err == ERR_ARG)
			ok = false;
		else
			sys_msleep(50); /* idle or temporarily out of connection slots */
	}
	netconn_delete(listener);
	return ok;
}

static void ftp_server(void *unused)
{
	(void)unused;
	for (;;)
	{
		bool ok = !listening() || serve();
		AcquireSRWLockExclusive(&ftp_lock);
		/* A new Start may have arrived while the old listener was closing. */
		if (!ok || !ftp_enabled)
		{
			ftp_running = false;
			ReleaseSRWLockExclusive(&ftp_lock);
			return;
		}
		ReleaseSRWLockExclusive(&ftp_lock);
	}
}

void ftp_server_start(void)
{
	AcquireSRWLockExclusive(&ftp_lock);
	ftp_enabled = true;
	if (!ftp_running)
	{
		sys_thread_t thread = sys_thread_new("ftp_server", ftp_server, NULL,
		                                     DEFAULT_THREAD_STACKSIZE, DEFAULT_THREAD_PRIO);
		ftp_running = thread != NULL;
		if (thread) CloseHandle(thread);
	}
	ReleaseSRWLockExclusive(&ftp_lock);
}

void ftp_server_stop(void)
{
	AcquireSRWLockExclusive(&ftp_lock);
	ftp_enabled = false;
	ReleaseSRWLockExclusive(&ftp_lock);
}
